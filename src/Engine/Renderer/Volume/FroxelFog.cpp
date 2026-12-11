#include "FroxelFog.h"

#include <Assets/ShaderLibrary.h>
#include <Base/Camera.h>
#include <Renderer/RenderGraph/RenderGraph.h>
#include <algorithm>

NAMESPACE_START

namespace {
constexpr auto fogFormat = TextureFormat::RGBA16_Float;
constexpr std::uint64_t pairedBytesPerVoxel = 2 * 4 * sizeof(std::uint16_t);

struct alignas(16) FogGridParameters {
    glm::mat4 inverseProjection;
    glm::mat4 worldFromView;
    glm::vec4 extinction; // 相机处消光的自然对数、高度衰减、近距、最大雾距。
    glm::vec4 fogColor;
    glm::uvec4 raster; // 场景宽高、瓦片宽度、保留字段。
};

static_assert(sizeof(FogGridParameters) == 176 && offsetof(FogGridParameters, raster) == 160);
constexpr BufferRange parameterRange{0, sizeof(FogGridParameters)};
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
    const CameraView& view, glm::ivec2 sceneExtent, const AnalyticFog& fog, const FroxelFogOptions& options,
    FroxelFogFallback& fallback) {
    fallback = FroxelFogFallback::ComputeUnavailable;
    if (!context.supportsStorageImageFormat(fogFormat, TextureKind::ThreeD)) return {};
    fallback = FroxelFogFallback::InvalidGrid;
    if (sceneExtent.x <= 0 || sceneExtent.y <= 0 || !options.tileSize || !options.depthSlices ||
        fog.maxDistance <= Camera::nearPlane || glm::any(glm::greaterThan(fog.color, glm::vec3(65504.f)))) return {};
    const auto tileSize = (std::min)(options.tileSize, std::uint32_t((std::max)(sceneExtent.x, sceneExtent.y)));
    const glm::uvec3 extent{1 + (std::uint32_t(sceneExtent.x) - 1) / tileSize,
        1 + (std::uint32_t(sceneExtent.y) - 1) / tileSize, options.depthSlices};
    const auto columns = std::uint64_t(extent.x) * extent.y;
    fallback = FroxelFogFallback::ImageBudgetExceeded;
    if (columns > options.imageBudgetBytes / pairedBytesPerVoxel / extent.z) return {};

    fallback = FroxelFogFallback::ShaderUnavailable;
    const auto programs = shaders.getFroxelFogPrograms();
    if (!programs || programs->integrate->layout().localSize[2] != 1) return {};
    const auto& inject = programs->inject;
    const auto& integrate = programs->integrate;
    fallback = FroxelFogFallback::Unavailable;
    if (!prepareImages(context, extent, columns * extent.z * pairedBytesPerVoxel)) return {};
    const FogGridParameters gridParameters{glm::inverse(view.projection), glm::inverse(view.view),
        {fog.logEyeExtinction, fog.heightFalloff, Camera::nearPlane, fog.maxDistance},
        {fog.color, 0.f}, {glm::uvec2(sceneExtent), tileSize, 0}};
    parameters_ = context.createBuffer({parameterRange.byteSize, BufferUsage::Storage, BufferHostAccess::None,
        "fog/grid-parameters"}, &gridParameters);
    if (!parameters_) return {};

    const auto parameters = graph.importBuffer("froxel parameters", *parameters_, parameterRange, BufferAccess::Undefined);
    const auto medium = graph.importTexture("froxel medium", *medium_);
    const auto integrated = graph.importTexture("froxel integrated scattering", *integrated_);
    graph.addPass("inject global fog medium", {{parameters, BufferAccess::StorageRead, parameterRange},
        {medium, TextureAccess::StorageWrite, baseLevel}},
        [inject, parameters, medium, groups = fogGroups(extent, *inject)](RenderContext* rhi, const RenderGraphPassInputs& inputs) {
            return rhi->dispatch(*inject, {{0, inputs.buffer(parameters, parameterRange), parameterRange}}, groups,
                {{1, inputs.storageImage(medium), {}}}) ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
        });
    graph.addPass("integrate fog along Z", {{parameters, BufferAccess::StorageRead, parameterRange},
        {medium, TextureAccess::StorageRead, baseLevel}, {integrated, TextureAccess::StorageWrite, baseLevel}},
        [integrate, parameters, medium, integrated, groups = fogGroups(glm::uvec3(extent.x, extent.y, 1), *integrate)](
            RenderContext* rhi, const RenderGraphPassInputs& inputs) {
            return rhi->dispatch(*integrate, {{0, inputs.buffer(parameters, parameterRange), parameterRange}}, groups,
                {{1, inputs.storageImage(medium), {}}, {2, inputs.storageImage(integrated), {}}})
                ? RenderGraphPassResult::Success : RenderGraphPassResult::Failed;
        });
    return {integrated, medium, programs->composite, extent, tileSize, imageBytes_};
}

NAMESPACE_END
