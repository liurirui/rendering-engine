#include "FroxelFog.h"
#include "FroxelLocalMedia.h"
#include "FroxelTemporalHistory.h"

#include <Assets/ShaderLibrary.h>
#include <Base/Camera.h>
#include <Renderer/RenderGraph/RenderGraph.h>
#include <Renderer/RenderCommand.h>
#include <RHI/Shader.h>
#include <Renderer/Lighting/ClusteredLights.h>
#include <Renderer/Shadow/LocalShadow.h>
#include <algorithm>
#include <cmath>

NAMESPACE_START

namespace {
constexpr auto fogFormat = TextureFormat::RGBA16_Float;
constexpr std::uint64_t pairedBytesPerVoxel = 2 * 4 * sizeof(std::uint16_t);

struct alignas(16) FogGridParameters {
    glm::mat4 inverseProjection;
    glm::mat4 worldFromView;
    glm::vec4 extinction; // 相机处消光的自然对数、高度衰减、近距、最大雾距。
    glm::vec4 fogColor; // RGB 为全局雾色，A 为全局介质启用标记。
    glm::uvec4 raster; // 场景宽高、瓦片宽度、局部介质数量。
    glm::vec4 sampleOffset; // XYZ 在各自子格内的采样偏移，零为格中心。W 为局部光层内采样数。
};

// 与 froxel_fog_storage.glsl 中的 std430 列主序声明配对。
static_assert(sizeof(FogGridParameters) == 192 && offsetof(FogGridParameters, inverseProjection) == 0 &&
    offsetof(FogGridParameters, worldFromView) == 64 && offsetof(FogGridParameters, extinction) == 128 &&
    offsetof(FogGridParameters, fogColor) == 144 && offsetof(FogGridParameters, raster) == 160 &&
    offsetof(FogGridParameters, sampleOffset) == 176);
constexpr BufferRange parameterRange{0, sizeof(FogGridParameters)};
constexpr BufferRange directionalRange{0, sizeof(FroxelDirectionalParameters)};
struct alignas(16) FogLocalLightParameters {
    glm::vec4 albedoAndAnisotropy;
    glm::uvec4 budgets; // 局部灯预算、阴影灯预算、图集列数、有效瓦片数。
};

struct alignas(16) FogLocalShadowParameters {
    FogLocalLightParameters lights;
    std::array<glm::mat4, maxLocalShadowTiles> clipFromWorld;
    std::array<glm::vec4, maxLocalShadowTiles / 4> depthScale; // 每个分量对应一块瓦片的透视深度系数。
};

// GPU 无阴影程序只读前缀。图集元数据与 froxel_fog_storage.glsl 的列主序布局对应。
static_assert(sizeof(FogLocalLightParameters) == 32 && offsetof(FogLocalLightParameters, budgets) == 16);
static_assert(maxLocalShadowTiles == 16 && sizeof(FogLocalShadowParameters) == 1120 &&
    offsetof(FogLocalShadowParameters, clipFromWorld) == 32 && offsetof(FogLocalShadowParameters, depthScale) == 1056);
constexpr BufferRange localLightingRange{0, sizeof(FogLocalLightParameters)};
constexpr BufferRange localShadowsRange{0, sizeof(FogLocalShadowParameters)};
constexpr std::array sunModes{FroxelFogInjection::Medium, FroxelFogInjection::Directional, FroxelFogInjection::DirectionalShadowed};
using FogInjectionPipelines = std::array<std::shared_ptr<const ComputePipeline>, sunModes.size()>;
constexpr TextureSubresourceRange baseLevel{0, 1, 0, 1};

std::array<std::uint32_t, 3> fogGroups(glm::uvec3 extent, const ComputePipeline& pipeline) {
    const auto& local = pipeline.layout().localSize;
    return {1 + (extent.x - 1) / local[0], 1 + (extent.y - 1) / local[1], 1 + (extent.z - 1) / local[2]};
}
}

void FroxelFog::trimImagesToBudget(std::uint64_t budgetBytes) {
    if (imageBytes_ <= budgetBytes) return;
    // 在本帧导入之前归还上帧的纹理。RHI 负责等待原生资源的在途使用结束。
    medium_.reset();
    integrated_.reset();
    extent_ = {};
    imageBytes_ = 0;
}

bool FroxelFog::prepareImages(RenderContext& context, glm::uvec3 extent, std::uint64_t imageBytes) {
    if (integrated_ && extent == extent_) return true;
    TextureDesc desc;
    desc.kind = TextureKind::ThreeD;
    desc.width = extent.x;
    desc.height = extent.y;
    desc.depth = extent.z;
    desc.format = fogFormat;
    desc.usage = TextureUsage::Storage | TextureUsage::Sampled;
    desc.sampler.minFilter = desc.sampler.magFilter = TexelFilter::Nearest;
    desc.sampler.addressMode = SamplerAddressMode::ClampToEdge;
    desc.debugName = "fog/medium";
    auto medium = context.createTexture(desc);
    if (!medium) return false;
    desc.debugName = "fog/integrated";
    auto integrated = context.createTexture(desc);
    if (!integrated) return false;
    medium_ = std::move(medium);
    integrated_ = std::move(integrated);
    extent_ = extent;
    imageBytes_ = imageBytes;
    return true;
}

FroxelFogGrid FroxelFog::schedule(RenderGraph& graph, RenderContext& context, ShaderLibrary& shaders,
    const CameraView& view, glm::ivec2 sceneExtent, const AnalyticFog* fog, float maxDistance,
    float sceneSeconds, const std::vector<RenderFogMedium>& localMedia, const FroxelFogOptions& options,
    const FroxelDirectionalInput& directionalInput, const std::shared_ptr<const ClusterLightGrid>& clusterGrid,
    const FroxelLocalShadowInput& localShadowInput, FroxelTemporalHistory* history, FroxelFogStats& stats) {
    auto& fallback = stats.fallback;
    fallback = FroxelFogFallback::ComputeUnavailable;
    const auto caps = context.computeCapabilities();
    if (!caps || !context.supportsStorageImageFormat(fogFormat, TextureKind::ThreeD)) return {};
    fallback = FroxelFogFallback::InvalidGrid;
    if (sceneExtent.x <= 0 || sceneExtent.y <= 0 || !options.tileSize || !options.depthSlices ||
        !std::isfinite(maxDistance) || maxDistance <= Camera::nearPlane ||
        (fog && glm::any(glm::greaterThan(fog->color, glm::vec3(65504.f))))) return {};
    const auto longest = static_cast<std::uint32_t>((std::max)(sceneExtent.x, sceneExtent.y));
    const auto gridSize = [&](std::uint32_t tile) {
        return glm::uvec3{1 + (std::uint32_t(sceneExtent.x) - 1) / tile,
            1 + (std::uint32_t(sceneExtent.y) - 1) / tile, options.depthSlices};
    };
    const auto maxColumns = options.imageBudgetBytes / pairedBytesPerVoxel / options.depthSlices;
    const auto fits = [&](std::uint32_t tile) {
        const auto size = gridSize(tile);
        return std::uint64_t(size.x) * size.y <= maxColumns;
    };
    // 先保证介质和积分两张图。列数随瓦片增大单调不增，二分找满足预算的最小值。
    // 请求值不回写，视口缩小时自动恢复。可选历史继续使用剩余预算。
    auto tileSize = (std::min)(options.tileSize, longest);
    if (!fits(tileSize)) {
        auto upper = (std::min)(options.budgetTileLimit, longest);
        fallback = FroxelFogFallback::ImageBudgetExceeded;
        if (upper <= tileSize || !fits(upper)) return {};
        while (tileSize < upper) {
            const auto middle = tileSize + (upper - tileSize) / 2;
            if (fits(middle)) upper = middle;
            else tileSize = middle + 1;
        }
    }
    const auto extent = gridSize(tileSize);
    const auto columns = std::uint64_t(extent.x) * extent.y;

    fallback = FroxelFogFallback::LocalMediumBudgetExceeded;
    auto local = buildFroxelLocalMedia(localMedia, view, glm::uvec2(sceneExtent), glm::uvec2(extent),
        tileSize, maxDistance, sceneSeconds, caps->maxStorageBufferRange);
    if (!local) return {};
    const auto localCount = static_cast<std::uint32_t>(local->media.size());
    const auto localReferences = localCount ? static_cast<std::uint32_t>(local->tileTable.size() - columns - 1) : 0;
    if (!fog && !localCount) {
        fallback = FroxelFogFallback::None;
        return {};
    }

    fallback = FroxelFogFallback::ShaderUnavailable;
    const auto programs = shaders.getFroxelFogPrograms();
    if (!programs || programs->integrate->layout().localSize[2] != 1) return {};
    const auto& inject = programs->inject;
    const auto& integrate = programs->integrate;
    fallback = FroxelFogFallback::Unavailable;
    if (!prepareImages(context, extent, columns * extent.z * pairedBytesPerVoxel)) return {};
    const auto temporalPrograms = history ? shaders.getFroxelTemporalPrograms() : FroxelTemporalPrograms{};
    const bool historyReady = temporalPrograms.seed && temporalPrograms.reproject &&
        history->prepare(context, {extent, glm::uvec2(sceneExtent), tileSize, maxDistance},
            imageBytes_, options.imageBudgetBytes - imageBytes_, temporalPrograms);
    const glm::vec3 jitter = historyReady && options.temporal.jitter ? history->sampleOffset() : glm::vec3(0.f);
    const float depthSamples = static_cast<float>(std::clamp(options.localLighting.depthSamples, 1u, 8u));
    const FogGridParameters gridParameters{glm::inverse(view.projection), glm::inverse(view.view),
        {fog ? fog->logEyeExtinction : 0.f, fog ? fog->heightFalloff : 0.f, Camera::nearPlane, maxDistance},
        fog ? glm::vec4(fog->color, 1.f) : glm::vec4(0.f), {glm::uvec2(sceneExtent), tileSize, localCount}, {jitter, depthSamples}};
    parameters_ = context.createBuffer({parameterRange.byteSize, BufferUsage::Storage, BufferHostAccess::None,
        "fog/grid-parameters"}, &gridParameters);
    // 即使帧中只有全局介质，带局部介质接口的程序也需要绑定有效的最小范围。
    if (local->media.empty()) local->media.emplace_back();
    if (local->tileTable.size() < 4) local->tileTable.resize(4, 0u);
    const BufferRange mediaRange{0, local->media.size() * sizeof(FroxelMediumData)};
    const BufferRange tileRange{0, local->tileTable.size() * sizeof(std::uint32_t)};
    localMedia_ = context.createBuffer({mediaRange.byteSize, BufferUsage::Storage, BufferHostAccess::None, "fog/local-media"},
        local->media.data());
    localTileTable_ = context.createBuffer({tileRange.byteSize, BufferUsage::Storage, BufferHostAccess::None, "fog/local-tiles"},
        local->tileTable.data());
    if (!parameters_ || !localMedia_ || !localTileTable_) return {};

    const auto parameters = graph.importBuffer("froxel parameters", *parameters_, parameterRange, BufferAccess::Undefined);
    const auto media = graph.importBuffer("froxel local media", *localMedia_, mediaRange, BufferAccess::Undefined);
    const auto tileTable = graph.importBuffer("froxel local tiles", *localTileTable_, tileRange, BufferAccess::Undefined);
    const auto medium = graph.importTexture("froxel medium", *medium_);
    const auto integrated = graph.importTexture("froxel integrated scattering", *integrated_);
    std::shared_ptr<const ComputePipeline> lit, shadowed;
    RenderGraphResourceHandle directionalBuffer, cascadeBuffer, singleShadow, cascadeAtlas;
    std::uint32_t cascadeCount = 0;
    std::vector<RenderGraphResourceAccess> injectionAccesses{{parameters, BufferAccess::StorageRead, parameterRange},
        {media, BufferAccess::StorageRead, mediaRange}, {tileTable, BufferAccess::StorageRead, tileRange},
        {medium, TextureAccess::StorageWrite, baseLevel}};

    directionalParameters_.reset();
    directionalCascadeParameters_.reset();
    if (const auto directional = prepareFroxelDirectionalLighting(directionalInput, options.directionalLighting)) {
        const auto lightPrograms = shaders.getFroxelFogPrograms(FroxelFogInjection::Directional);
        const auto shadowPrograms = (directional->singleDepth.isValid() || directional->cascadeAtlas.isValid())
            ? shaders.getFroxelFogPrograms(FroxelFogInjection::DirectionalShadowed) : std::nullopt;
        if (lightPrograms || shadowPrograms) {
            directionalParameters_ = context.createBuffer({directionalRange.byteSize, BufferUsage::Storage, BufferHostAccess::None,
                "fog/directional-parameters"}, &directional->parameters);
        }
        if (directionalParameters_) {
            directionalBuffer = graph.importBuffer("froxel directional parameters", *directionalParameters_, directionalRange, BufferAccess::Undefined);
            injectionAccesses.emplace_back(directionalBuffer, BufferAccess::StorageRead, directionalRange);
            if (lightPrograms) lit = lightPrograms->inject;
            if (shadowPrograms) {
                shadowed = shadowPrograms->inject;
                singleShadow = directional->singleDepth;
                if (singleShadow.isValid()) injectionAccesses.push_back(directionalInput.reuseDepth ?
                    RenderGraphResourceAccess::sampleIfAvailable(singleShadow) : RenderGraphResourceAccess::sampleIfWritten(singleShadow));
                if (directional->cascadeParameters) {
                    directionalCascadeParameters_ = context.createBuffer({directionalRange.byteSize, BufferUsage::Storage,
                        BufferHostAccess::None, "fog/directional-cascade-parameters"}, &*directional->cascadeParameters);
                    if (directionalCascadeParameters_) {
                        cascadeCount = directional->cascadeParameters->shadow.x;
                        cascadeAtlas = directional->cascadeAtlas;
                        cascadeBuffer = graph.importBuffer("froxel cascade parameters", *directionalCascadeParameters_,
                            directionalRange, BufferAccess::Undefined);
                        injectionAccesses.emplace_back(cascadeBuffer, BufferAccess::StorageRead, directionalRange);
                        injectionAccesses.push_back(directionalInput.reuseAtlas ?
                            RenderGraphResourceAccess::sampleIfAvailable(cascadeAtlas) : RenderGraphResourceAccess::sampleIfWritten(cascadeAtlas));
                    }
                }
            }
        }
    }

    FogInjectionPipelines clustered, localShadowed;
    RenderGraphResourceHandle localLightingBuffer, localShadowAtlas;
    BufferRange localParameterRange = localLightingRange;
    std::uint32_t localShadowProjections = 0;
    localLightingParameters_.reset();
    const auto& localLight = options.localLighting;
    if (clusterGrid && localLight.enabled && localLight.maxLightsPerVoxel && std::isfinite(localLight.anisotropy) &&
        !glm::any(glm::isnan(localLight.scatteringAlbedo)) && !glm::any(glm::isinf(localLight.scatteringAlbedo))) {
        const auto& clusterAddress = clusterGrid->addressContract;
        const bool canSampleAtlas = localLight.maxShadowedLightsPerVoxel && localShadowInput.atlas.isValid() &&
            localShadowInput.plan && !localShadowInput.plan->tiles.empty() && caps->maxSampledTextureBindings > 12 &&
            caps->maxStorageBufferRange >= localShadowsRange.byteSize;
        const std::array sunAvailable{true, bool(lit), bool(shadowed)};
        for (std::size_t mode = 0; mode < sunModes.size(); ++mode) {
            if (!sunAvailable[mode]) continue;
            if (const auto programs = shaders.getFroxelFogPrograms(sunModes[mode], clusterAddress))
                clustered[mode] = programs->inject;
            if (canSampleAtlas) {
                if (const auto programs = shaders.getFroxelFogPrograms(sunModes[mode], clusterAddress, true))
                    localShadowed[mode] = programs->inject;
            }
        }
        const FogLocalLightParameters lightingParameters{
            {glm::clamp(localLight.scatteringAlbedo, 0.f, 1.f), std::clamp(localLight.anisotropy, -.95f, .95f)},
            {localLight.maxLightsPerVoxel, 0, 0, 0}};
        const auto hasProgram = [](const auto& pipeline) { return bool(pipeline); };
        if (std::any_of(localShadowed.begin(), localShadowed.end(), hasProgram)) {
            const auto& plan = *localShadowInput.plan;
            FogLocalShadowParameters atlasParameters{};
            // 值初始化不能依赖 GLM 默认构造是否清零。未分配瓦片不参与采样。
            atlasParameters.clipFromWorld.fill(glm::mat4(1.f));
            atlasParameters.depthScale.fill(glm::vec4(0.f));
            atlasParameters.lights = lightingParameters;
            atlasParameters.lights.budgets.y = localLight.maxShadowedLightsPerVoxel;
            atlasParameters.lights.budgets.z = static_cast<std::uint32_t>(plan.tilesPerRow);
            atlasParameters.lights.budgets.w = static_cast<std::uint32_t>(plan.tiles.size());
            for (const auto& tile : plan.tiles) {
                atlasParameters.clipFromWorld[tile.index] = tile.clipFromWorld;
                atlasParameters.depthScale[tile.index / 4][tile.index % 4] = tile.perspectiveDepthScale;
            }
            localLightingParameters_ = context.createBuffer({localShadowsRange.byteSize, BufferUsage::Storage, BufferHostAccess::None,
                "fog/local-shadow-parameters"}, &atlasParameters);
            if (localLightingParameters_) {
                localShadowAtlas = localShadowInput.atlas;
                localShadowProjections = atlasParameters.lights.budgets.w;
                localParameterRange = localShadowsRange;
                using Access = RenderGraphResourceAccess;
                injectionAccesses.push_back(localShadowInput.needsThisFrameWrite
                    ? Access::sampleIfWritten(localShadowAtlas) : Access::sampleIfAvailable(localShadowAtlas));
            }
        }
        if (!localLightingParameters_ && std::any_of(clustered.begin(), clustered.end(), hasProgram)) {
            localLightingParameters_ = context.createBuffer({localLightingRange.byteSize, BufferUsage::Storage, BufferHostAccess::None,
                "fog/local-lighting-parameters"}, &lightingParameters);
        }
        if (localLightingParameters_) {
            using Access = RenderGraphResourceAccess;
            localLightingBuffer = graph.importBuffer("froxel local lighting parameters", *localLightingParameters_,
                localParameterRange, BufferAccess::Undefined);
            injectionAccesses.emplace_back(localLightingBuffer, BufferAccess::StorageRead, localParameterRange);
            injectionAccesses.push_back(Access::readComputeStorageIfAvailable(clusterGrid->parameters.handle, clusterGrid->parameters.range(), true));
            injectionAccesses.push_back(Access::readComputeStorageIfAvailable(clusterGrid->lights.handle, clusterGrid->lights.range(), true));
            injectionAccesses.push_back(Access::readComputeStorageIfAvailable(clusterGrid->spans.handle, clusterGrid->spans.range()));
            injectionAccesses.push_back(Access::readComputeStorageIfAvailable(clusterGrid->indices.handle, clusterGrid->indices.range()));
        }
    }

    graph.addPass("inject fog media", std::move(injectionAccesses),
        [inject, lit, shadowed, clustered, localShadowed, parameters, medium, media, tileTable, mediaRange,
            tileRange, directionalBuffer, cascadeBuffer, singleShadow, cascadeAtlas, cascadeCount, clusterGrid, localLightingBuffer,
            localParameterRange, localShadowAtlas, localShadowProjections, extent, &stats](RenderContext* rhi,
            const RenderGraphPassInputs& inputs) {
            const auto* atlas = inputs.sampledTexture(cascadeAtlas);
            const auto* depth = atlas ? atlas : inputs.sampledTexture(singleShadow);
            const auto& unshadowed = lit ? lit : inject;
            auto pipeline = depth ? shadowed : unshadowed;
            std::vector<ComputeBufferBinding> buffers{{0, inputs.buffer(parameters, parameterRange), parameterRange},
                {3, inputs.buffer(media, mediaRange), mediaRange}, {4, inputs.buffer(tileTable, tileRange), tileRange}};
            const std::vector<ComputeImageBinding> images{{1, inputs.storageImage(medium), {}}};
            if (depth || lit)
                buffers.push_back({5, inputs.buffer(atlas ? cascadeBuffer : directionalBuffer, directionalRange), directionalRange});
            const auto sunMode = static_cast<std::size_t>(depth ? FroxelFogInjection::DirectionalShadowed :
                (lit ? FroxelFogInjection::Directional : FroxelFogInjection::Medium));
            const auto* localDepth = inputs.sampledTexture(localShadowAtlas);
            const bool canUseLocalShadows = localDepth && localShadowed[sunMode];
            const auto& clusterPipeline = canUseLocalShadows ? localShadowed[sunMode] : clustered[sunMode];
            std::vector<ComputeSampledTextureBinding> sampled;
            if (depth) sampled.push_back({6, depth});
            bool usedClusters = false;
            bool usedLocalShadows = false;
            if (localLightingBuffer.isValid() && clusterPipeline) {
                const std::array<ComputeBufferBinding, 5> lightBuffers{
                    clusterGrid->parameters.binding(7, inputs), clusterGrid->lights.binding(8, inputs),
                    clusterGrid->spans.binding(9, inputs), clusterGrid->indices.binding(10, inputs),
                    ComputeBufferBinding{11, inputs.buffer(localLightingBuffer, localParameterRange), localParameterRange}};
                if (std::all_of(lightBuffers.begin(), lightBuffers.end(), [](const auto& binding) { return binding.buffer != nullptr; })) {
                    buffers.insert(buffers.end(), lightBuffers.begin(), lightBuffers.end());
                    pipeline = clusterPipeline;
                    usedClusters = true;
                    if (canUseLocalShadows) {
                        sampled.push_back({12, localDepth});
                        usedLocalShadows = true;
                    }
                }
            }
            const auto groups = fogGroups(extent, *pipeline);
            const bool dispatched = sampled.empty() ? rhi->dispatch(*pipeline, buffers, groups, images)
                : rhi->dispatch(*pipeline, buffers, groups, images, sampled);
            if (!dispatched) return RenderGraphPassResult::Failed;
            if (usedClusters) stats.localLighting = usedLocalShadows
                ? FroxelLocalLightingStatus::ClusteredShadowed : FroxelLocalLightingStatus::Clustered;
            if (usedLocalShadows) stats.localShadowProjections = localShadowProjections;
            if (depth) {
                stats.directionalLighting = FroxelDirectionalLightingStatus::Shadowed;
                stats.directionalShadowProjections = atlas ? cascadeCount : 1;
            } else if (lit) {
                stats.directionalLighting = FroxelDirectionalLightingStatus::Unshadowed;
            }
            return RenderGraphPassResult::Success;
        });
    const auto filtered = historyReady
        ? history->schedule(graph, context, temporalPrograms, medium, parameters, parameterRange, view,
            std::clamp(options.temporal.feedback, 0.f, .98f)) : FroxelTemporalOutput{{}, FroxelTemporalStatus::Unavailable};
    std::vector<RenderGraphResourceAccess> integrationUses{{parameters, BufferAccess::StorageRead, parameterRange},
        {medium, TextureAccess::StorageRead, baseLevel}, {integrated, TextureAccess::StorageWrite, baseLevel}};
    if (filtered.medium.isValid())
        integrationUses.push_back(RenderGraphResourceAccess::readStorageImageIfWritten(filtered.medium, baseLevel));
    graph.addPass("integrate fog along Z", std::move(integrationUses),
        [integrate, parameters, medium, filtered, integrated, groups = fogGroups(glm::uvec3(extent.x, extent.y, 1), *integrate),
            &stats](RenderContext* rhi, const RenderGraphPassInputs& inputs) {
            const auto* filteredSource = inputs.storageImage(filtered.medium);
            const auto* source = filteredSource ? filteredSource : inputs.storageImage(medium);
            if (!rhi->dispatch(*integrate, {{0, inputs.buffer(parameters, parameterRange), parameterRange}}, groups,
                {{1, source, {}}, {2, inputs.storageImage(integrated), {}}})) return RenderGraphPassResult::Failed;
            if (filteredSource) stats.temporal = filtered.status;
            return RenderGraphPassResult::Success;
        });
    return {integrated, medium, programs->composite, extent, tileSize, imageBytes_ * (historyReady ? 2u : 1u), maxDistance,
        localCount, localReferences};
}

RenderGraphResourceHandle addFroxelDebugSlice(RenderGraph& graph, ShaderLibrary& shaders, const Geometry& quad,
    const FroxelFogGrid& grid, FroxelDebugView mode, std::uint32_t slice, FroxelFogStats& stats) {
    if (mode == FroxelDebugView::None || !grid.composite) return {};
    const auto shader = shaders.getPassStrict(ShaderHandle(ShaderLibrary::FroxelFogDebugShaderName()), ShaderPassType::Forward);
    if (!shader) return {};
    const auto source = mode == FroxelDebugView::Density || mode == FroxelDebugView::Source ? grid.medium : grid.integrated;
    const auto chosenSlice = (std::min)(slice, grid.extent.z - 1);
    constexpr auto name = "scene/fog-debug-slice";
    RenderTargetDesc desc;
    desc.debugName = name;
    desc.width = static_cast<int>(grid.extent.x);
    desc.height = static_cast<int>(grid.extent.y);
    RenderTargetColorDesc color;
    color.format = TextureFormat::RGBA16_Float;
    color.sampler.addressMode = SamplerAddressMode::ClampToEdge;
    color.sampler.minFilter = TexelFilter::Nearest;
    color.sampler.magFilter = TexelFilter::Nearest;
    desc.colors.push_back(color);
    const auto output = graph.createTransientFramebuffer(name, desc);
    graph.addPass(name, {RenderGraphResourceAccess::sampleIfWritten(source), {output.colors.front(), TextureAccess::ColorAttachment}},
        [&graph, &quad, &stats, shader, source, chosenSlice, mode, name, target = output.framebuffer]
        (RenderContext* context, const RenderGraphPassInputs& inputs) {
            const auto* volume = inputs.sampledTexture(source);
            auto* framebuffer = graph.framebufferTarget(target);
            if (!volume || !framebuffer || !context->beginRendering(framebuffer->framebuffer())) return RenderGraphPassResult::Skipped;
            const bool bound = context->bindPassTexture3D(0, *volume);
            const bool drawn = bound && runRenderCommand(name, [&] {
                GraphicsPipeline pipeline;
                pipeline.shader = shader.get();
                pipeline.rasterizationState.cullMode = CullMode::None;
                context->setDepthStencilState({false, false});
                context->bindPipeline(pipeline);
                shader->setInt("volumeTexture", 0);
                shader->setInt("depthSlice", static_cast<int>(chosenSlice));
                shader->setInt("mode", static_cast<int>(mode));
                context->draw(quad, 0, 6);
            });
            if (bound) context->restorePassTexture3D(0);
            const bool ended = runRenderCommand(name, [&] { context->endRendering(); });
            if (!context->checkErrors(name) || !ended) return RenderGraphPassResult::Failed;
            if (!drawn) return RenderGraphPassResult::Skipped;
            stats.debugSlice = chosenSlice;
            return RenderGraphPassResult::Success;
        });
    return output.colors.front();
}

NAMESPACE_END
