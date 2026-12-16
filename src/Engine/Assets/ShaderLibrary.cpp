#include "ShaderLibrary.h"

#include <Base/Logger.h>
#include <RHI/Shader.h>
#include <RHI/ShaderLayout.h>
#include <RHI/ShaderSource.h>
#include <RHI/RenderContext.h>
#include <algorithm>
#include <functional>
#include <sstream>
#include <string_view>

NAMESPACE_START

namespace {

int passKey(ShaderPassType pass) {
    return static_cast<int>(pass);
}

const char* passName(ShaderPassType pass) {
    switch (pass) {
        case ShaderPassType::Forward: return "forward";
        case ShaderPassType::Shadow: return "shadow";
        case ShaderPassType::Debug: return "debug";
    }
    return "unknown";
}

void logSourceDiagnostics(const shader_source::ExpandedSource& source, const std::string& program, const char* stage) {
    if (!source.usesIncludes) return;
    for (std::size_t index = 0; index < source.files.size(); ++index) {
        Logger::Info("Shader source number. name=" + program + ", stage=" + stage + ", id=" +
            std::to_string(index) + ", path=" + source.files[index].generic_string());
    }
}

std::string injectDefines(const std::string& source, const std::vector<std::string>& defines) {
    if (defines.empty()) {
        return source;
    }

    std::ostringstream block;
    for (const std::string& define : defines) {
        if (!define.empty()) {
            block << "#define " << define << "\n";
        }
    }

    const auto versionEnd = glsl_source::versionDirectiveEnd(source);
    if (versionEnd == std::string::npos) return block.str() + source;
    const bool endsInNewline = source[versionEnd - 1] == '\n' || source[versionEnd - 1] == '\r';
    const auto lineBreak = endsInNewline ? "" : "\n";
    if (versionEnd < source.size()) {
        const auto nextLine = 1 + glsl_source::countLineBreaks(std::string_view(source).substr(0, versionEnd));
        block << "#line " << nextLine << "\n";
    }
    return source.substr(0, versionEnd) + lineBreak + block.str() + source.substr(versionEnd);
}

void normalizeDefines(std::vector<std::string>& defines) {
    std::sort(defines.begin(), defines.end());
    defines.erase(std::unique(defines.begin(), defines.end()), defines.end());
}

std::uint64_t sourceHash(std::string_view source) {
    // FNV-1a 以 LF 为行尾，兼容 Git 在 Windows 检出时转换为 CRLF。
    std::uint64_t hash = 14695981039346656037ull;
    for (std::size_t index = 0; index < source.size(); ++index) {
        if (source[index] == '\r' && index + 1 < source.size() && source[index + 1] == '\n') continue;
        hash = (hash ^ static_cast<unsigned char>(source[index])) * 1099511628211ull;
    }
    return hash;
}

bool matchesStandardShadowSource(std::string_view vertex, std::string_view fragment, bool deformed) {
    // 修改已核验的深度源码后，先核对投影、几何、形变、双面和遮罩输入，再更新对应源码指纹。
    constexpr std::uint64_t staticVertexHash = 0xf79b887b0bbb26f7ull;
    constexpr std::uint64_t deformedVertexHash = 0x11723ac0c17989d0ull;
    constexpr std::uint64_t fragmentHash = 0x9e2ed745f3d4de7eull;
    return sourceHash(vertex) == (deformed ? deformedVertexHash : staticVertexHash) && sourceHash(fragment) == fragmentHash;
}

constexpr auto clusterLayoutPath = "resources/shaders/lighting/cluster_data.glsl";
constexpr auto clusterAddressPath = "resources/shaders/lighting/cluster_address.glsl";
constexpr auto froxelContractPath = "resources/shaders/froxel_fog_depth.glsl";
constexpr auto analyticFogContractPath = "resources/shaders/analytic_fog.glsl";
constexpr auto sceneGradeContractPath = "resources/shaders/scene_grade_shaper.glsl";
constexpr auto sceneGradeToneMapName = "engine/display/tone-map-grade";
constexpr auto dofDepthSourcePath = "resources/shaders/post_dof_depth.glsl";
constexpr auto dofLayersName = "engine/post/dof-layers";
constexpr auto dofExpandNearName = "engine/post/dof-expand-near";
constexpr auto dofGatherName = "engine/post/dof-gather";
constexpr auto dofCompositeName = "engine/post/dof-composite";
constexpr auto fogStoragePath = "resources/shaders/froxel_fog_storage.glsl";
constexpr auto fogSeedHistory = "engine/scene/fog-seed-history";
constexpr auto fogReprojectHistory = "engine/scene/fog-reproject-history";
constexpr auto fogDirectionalInject = "engine/scene/fog-inject-directional";
constexpr auto fogShadowedInject = "engine/scene/fog-inject-directional-shadowed";
constexpr auto fogClusteredInject = "engine/scene/fog-inject-clustered";
constexpr auto fogClusteredDirectionalInject = "engine/scene/fog-inject-clustered-directional";
constexpr auto fogClusteredShadowedInject = "engine/scene/fog-inject-clustered-directional-shadowed";
constexpr auto fogLocalShadowsInject = "engine/scene/fog-inject-local-shadows";
constexpr auto fogLocalShadowsDirectionalInject = "engine/scene/fog-inject-local-shadows-directional";
constexpr auto fogLocalShadowsCombinedInject = "engine/scene/fog-inject-local-and-directional-shadows";
// 修改独立的存储声明时须同步核对 C++ 的矩阵主序、成员偏移、记录步长和绑定，再更新其指纹。
constexpr std::uint64_t clusterStorageHash = 0xfc88255663aa225aull;
constexpr std::uint64_t fogStorageHash = 0x94805f4ee530eeeaull;

bool matchesStorageContract(const std::vector<std::string>& declarations, std::uint64_t expected) {
    return declarations.size() == 1 && sourceHash(declarations.front()) == expected;
}

} // 匿名命名空间结束

const char* ShaderLibrary::DefaultLitShaderName() { return "engine/default-lit"; }
const char* ShaderLibrary::DepthOnlyShaderName() { return "engine/depth-only"; }
const char* ShaderLibrary::DeformedDepthShaderName() { return "engine/deformed-depth"; }
const char* ShaderLibrary::LightDebugShaderName() { return "engine/light-debug"; }
const char* ShaderLibrary::ScreenShaderName() { return "engine/screen"; }
const char* ShaderLibrary::OpaqueColorCopyShaderName() { return "engine/scene/opaque-color-copy"; }
const char* ShaderLibrary::ScreenSpaceAoShaderName() { return "engine/scene/screen-space-ao"; }
const char* ShaderLibrary::GtaoShaderName() { return "engine/scene/gtao"; }
const char* ShaderLibrary::SceneDepthHierarchyShaderName() { return "engine/scene/hi-z-base"; }
const char* ShaderLibrary::SceneTransmissionInputShaderName() { return "engine/scene/transmission-input"; }
const char* ShaderLibrary::WeightedTransparencyCompositeShaderName() { return "engine/scene/weighted-transparency-composite"; }
const char* ShaderLibrary::SceneDepthReduceShaderName() { return "engine/scene/hi-z-reduce"; }
const char* ShaderLibrary::SceneColorReduceShaderName() { return "engine/scene/opaque-mips-reduce"; }
const char* ShaderLibrary::ScreenSpaceReflectionShaderName() { return "engine/scene/ssr-trace"; }
const char* ShaderLibrary::ScreenSpaceReflectionCompositeShaderName() { return "engine/scene/ssr-composite"; }
const char* ShaderLibrary::ScreenSpaceReflectionReduceShaderName() { return "engine/scene/ssr-reduce"; }
const char* ShaderLibrary::AnalyticFogShaderName() { return "engine/scene/analytic-fog"; }
const char* ShaderLibrary::FroxelFogInjectShaderName() { return "engine/scene/fog-inject"; }
const char* ShaderLibrary::FroxelFogIntegrateShaderName() { return "engine/scene/fog-integrate"; }
const char* ShaderLibrary::FroxelFogDebugShaderName() { return "engine/scene/fog-debug-slice"; }
const char* ShaderLibrary::ToneMapShaderName() { return "engine/display/tone-map"; }
const char* ShaderLibrary::SceneGradeBakeShaderName() { return "engine/display/bake-grade"; }
const char* ShaderLibrary::SceneGradeCopyShaderName() { return "engine/display/copy-grade"; }
const char* ShaderLibrary::DisplayLensShaderName() { return "engine/display/lens"; }
const char* ShaderLibrary::LuminanceClearShaderName() { return "engine/luminance/histogram-clear"; }
const char* ShaderLibrary::ClusterLightCountShaderName() { return "engine/lighting/cluster-count"; }
const char* ShaderLibrary::ClusterLightPrefixShaderName() { return "engine/lighting/cluster-prefix"; }
const char* ShaderLibrary::ClusterLightFillShaderName() { return "engine/lighting/cluster-fill"; }
const char* ShaderLibrary::LuminanceHistogramShaderName() { return "engine/luminance/histogram-accumulate"; }
const char* ShaderLibrary::LuminanceSampledHistogramShaderName() { return "engine/luminance/histogram-accumulate-sampled"; }
const char* ShaderLibrary::LuminanceReduceShaderName() { return "engine/luminance/histogram-reduce"; }
const char* ShaderLibrary::LuminanceRasterShaderName() { return "engine/luminance/raster-reduce"; }
const char* ShaderLibrary::ExposureAdaptShaderName() { return "engine/display/adapt-exposure"; }
const char* ShaderLibrary::FxaaShaderName() { return "engine/display/fxaa"; }
const char* ShaderLibrary::SmaaShaderName() { return "engine/display/smaa"; }
const char* ShaderLibrary::SceneHistoryShaderName() { return "engine/temporal/scene-history"; }
const char* ShaderLibrary::HistoryReprojectionShaderName() { return "engine/temporal/reprojection"; }
const char* ShaderLibrary::HistoryDepthTestShaderName() { return "engine/temporal/depth-test"; }
const char* ShaderLibrary::HistoryColorClipShaderName() { return "engine/temporal/color-clip"; }
const char* ShaderLibrary::TemporalPhaseShaderName() { return "engine/temporal/phase"; }
const char* ShaderLibrary::TemporalResolveShaderName() { return "engine/temporal/resolve"; }
const char* ShaderLibrary::TemporalSceneColorShaderName() { return "engine/temporal/scene-color"; }
const char* ShaderLibrary::ExternalReactiveMaskShaderName() { return "engine/temporal/external-reactive-mask"; }
const char* ShaderLibrary::TemporalDebugShaderName() { return "engine/temporal/debug"; }
const char* ShaderLibrary::ForegroundMotionShaderName() { return "engine/temporal/foreground-motion"; }
const char* ShaderLibrary::PostProcessShaderName() { return "engine/post-process"; }
const char* ShaderLibrary::ToonOutlineEdgeShaderName() { return "engine/toon-outline-edge"; }
const char* ShaderLibrary::ToonOutlineCompositeShaderName() { return "engine/toon-outline-composite"; }
const char* ShaderLibrary::IBLShaderName() { return "engine/ibl"; }

void ShaderLibrary::setRootPath(std::string rootPath) {
    std::replace(rootPath.begin(), rootPath.end(), '\\', '/');
    while (!rootPath.empty() && rootPath.back() == '/') {
        rootPath.pop_back();
    }
    if (rootPath_ != rootPath && builtinsRegistered_) requestReload();
    rootPath_ = std::move(rootPath);
    registerBuiltinTechniques();
}

void ShaderLibrary::registerBuiltinTechniques() {
    if (builtinsRegistered_) {
        return;
    }
    builtinsRegistered_ = true;

    ShaderTechniqueDesc defaultLit;
    defaultLit.name = DefaultLitShaderName();
    defaultLit.passes[passKey(ShaderPassType::Forward)] = {
        "resources/shaders/default_lit.vert", "resources/shaders/default_lit.frag", "", true, true, true, {"MATERIAL_NORMAL_MAP", "MATERIAL_TOON",
            "MATERIAL_TERRAIN_DETAIL", "MATERIAL_FOLIAGE_LIGHTING"}, true, true };
    registerTechnique(defaultLit);
    registerPass(ToonOutlineEdgeShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/toon_outline_edge.frag", ""});
    registerPass(ToonOutlineCompositeShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/toon_outline_composite.frag", ""});

    ShaderTechniqueDesc depthOnly;
    depthOnly.name = DepthOnlyShaderName();
    depthOnly.passes[passKey(ShaderPassType::Shadow)] = {
        "resources/shaders/depth_only.vert", "resources/shaders/depth_only.frag", "" };
    registerTechnique(depthOnly);
    ShaderTechniqueDesc deformedDepth;
    deformedDepth.name = DeformedDepthShaderName();
    deformedDepth.passes[passKey(ShaderPassType::Shadow)] = {
        "resources/shaders/deformed_depth.vert", "resources/shaders/depth_only.frag", "" };
    registerTechnique(deformedDepth);

    ShaderTechniqueDesc lightDebug;
    lightDebug.name = LightDebugShaderName();
    lightDebug.passes[passKey(ShaderPassType::Debug)] = {
        "resources/shaders/light_debug.vert", "resources/shaders/light_debug.frag", "" };
    registerTechnique(lightDebug);

    const auto registerIbl = [&](const char* name, const char* vertex, const char* fragment) {
        registerPass(std::string(IBLShaderName()) + "/" + name, ShaderPassType::Forward, {vertex, fragment, ""});
    };
    constexpr auto cubeVertex = "resources/shaders/ibl_cubemap.vert";
    registerIbl("equirectangular", cubeVertex, "resources/shaders/ibl_equirectangular.frag");
    registerIbl("irradiance", cubeVertex, "resources/shaders/ibl_irradiance.frag");
    registerIbl("prefilter", cubeVertex, "resources/shaders/ibl_prefilter.frag");
    registerIbl("brdf-lut", "resources/shaders/ibl_brdf.vert", "resources/shaders/ibl_brdf.frag");

    registerPass(SceneHistoryShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/scene_history.frag", ""});
    registerPass(HistoryReprojectionShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/history_reprojection.frag", ""});
    registerPass(HistoryDepthTestShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/history_depth_test.frag", ""});
    registerPass(HistoryColorClipShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/history_color_clip.frag", ""});
    registerPass(TemporalPhaseShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/temporal_phase.frag", ""});
    registerPass(TemporalResolveShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/temporal_resolve.frag", ""});
    registerPass(TemporalSceneColorShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/temporal_scene_color.frag", ""});
    registerPass(ExternalReactiveMaskShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/temporal_external_reactive_mask.frag", ""});
    registerPass(TemporalDebugShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/temporal_debug.frag", ""});
    registerPass(ForegroundMotionShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/foreground_motion.frag", ""});
    registerPass(dofLayersName, ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/post_dof_layers.frag", ""});
    registerPass(dofExpandNearName, ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/post_dof_expand_near.frag", ""});
    registerPass(dofGatherName, ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/post_dof_gather.frag", ""});
    registerPass(dofCompositeName, ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/post_dof_composite.frag", ""});
    registerPass(DisplayLensShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/display_lens.frag", ""});
    registerPass(ToneMapShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/display_tonemap.frag", ""});
    registerPass(sceneGradeToneMapName, ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/display_tonemap_grade.frag", ""});
    registerPass(SceneGradeBakeShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/scene_grade_bake.frag", ""});
    registerComputePass(SceneGradeCopyShaderName(), {"resources/shaders/scene_grade_copy.comp", {},
        {{1, TextureFormat::RGBA16_Float, TextureAccess::StorageWrite, TextureKind::ThreeD}}, {0}});
    registerComputePass(ClusterLightCountShaderName(), {"resources/shaders/lighting/cluster_lists.comp",
        {{0, BufferAccess::StorageRead}, {1, BufferAccess::StorageRead}, {2, BufferAccess::StorageWrite}}});
    registerComputePass(ClusterLightPrefixShaderName(), {"resources/shaders/lighting/cluster_lists.comp",
        {{0, BufferAccess::StorageRead}, {1, BufferAccess::StorageRead}, {2, BufferAccess::StorageWrite}, {3, BufferAccess::StorageWrite}}});
    registerComputePass(ClusterLightFillShaderName(), {"resources/shaders/lighting/cluster_lists.comp",
        {{0, BufferAccess::StorageRead}, {1, BufferAccess::StorageRead}, {2, BufferAccess::StorageRead}, {3, BufferAccess::StorageWrite}}});
    registerComputePass(LuminanceClearShaderName(),
        {"resources/shaders/luminance_histogram_clear.comp", {{0, BufferAccess::StorageWrite}}, {}});
    registerComputePass(LuminanceHistogramShaderName(), {"resources/shaders/luminance_histogram_accumulate.comp",
        {{0, BufferAccess::StorageReadWrite}}, {{1, TextureFormat::RGBA32_Float, TextureAccess::StorageRead}}});
    registerComputePass(LuminanceSampledHistogramShaderName(), {"resources/shaders/luminance_histogram_accumulate.comp",
        {{0, BufferAccess::StorageReadWrite}}, {}, {1}});
    registerComputePass(LuminanceReduceShaderName(), {"resources/shaders/luminance_histogram_reduce.comp",
        {{0, BufferAccess::StorageRead}, {2, BufferAccess::StorageRead}}, {{1, TextureFormat::RGBA32_Float, TextureAccess::StorageWrite}}});
    registerPass(LuminanceRasterShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/luminance_raster_reduce.frag", ""});
    registerPass(ExposureAdaptShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/exposure_adapt.frag", ""});
    registerPass(FxaaShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/display_fxaa.frag", ""});
    registerPass(SmaaShaderName(), ShaderPassType::Forward,
        { "resources/shaders/fullscreen.vert", "resources/shaders/display_smaa.frag", "" });
    registerPass(ScreenShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/screen_present.frag", ""});
    registerPass(OpaqueColorCopyShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/opaque_color_copy.frag", ""});
    registerPass(ScreenSpaceAoShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/screen_space_ao.frag", ""});
    registerPass(GtaoShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/screen_space_gtao.frag", ""});
    registerPass(SceneDepthHierarchyShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/scene_depth_hierarchy.frag", ""});
    registerPass(SceneTransmissionInputShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/scene_depth_hierarchy.frag", ""});
    registerPass(WeightedTransparencyCompositeShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/weighted_transparency_composite.frag", ""});
    registerComputePass(SceneDepthReduceShaderName(), {"resources/shaders/scene_depth_reduce.comp", {},
        {{0, TextureFormat::RGBA32_Float, TextureAccess::StorageRead}, {1, TextureFormat::RGBA32_Float, TextureAccess::StorageWrite}}});
    registerComputePass(SceneColorReduceShaderName(), {"resources/shaders/scene_color_reduce.comp", {},
        {{0, TextureFormat::RGBA32_Float, TextureAccess::StorageRead}, {1, TextureFormat::RGBA32_Float, TextureAccess::StorageWrite}}});
    registerPass(ScreenSpaceReflectionShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/screen_space_reflection.frag", ""});
    registerPass(ScreenSpaceReflectionCompositeShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/screen_space_reflection_composite.frag", ""});
    registerComputePass(ScreenSpaceReflectionReduceShaderName(), {"resources/shaders/screen_space_reflection_reduce.comp",
        {{0, BufferAccess::StorageWrite}}, {{1, TextureFormat::RGBA32_Float, TextureAccess::StorageRead}}});
    registerPass(AnalyticFogShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/analytic_fog.frag", ""});
    ComputeShaderPassDesc fogInject{"resources/shaders/froxel_fog.comp",
        {{0, BufferAccess::StorageRead}, {3, BufferAccess::StorageRead}, {4, BufferAccess::StorageRead}},
        {{1, TextureFormat::RGBA16_Float, TextureAccess::StorageWrite, TextureKind::ThreeD}}};
    const auto registerFogClustered = [this](const char* name, const char* shadowedName, ComputeShaderPassDesc desc) {
        for (std::uint32_t binding = 7; binding <= 11; ++binding)
            desc.storageBuffers.push_back({binding, BufferAccess::StorageRead});
        registerComputePass(name, desc);
        desc.sampledTextureSlots.push_back(12);
        registerComputePass(shadowedName, std::move(desc));
    };
    registerComputePass(FroxelFogInjectShaderName(), fogInject);
    registerFogClustered(fogClusteredInject, fogLocalShadowsInject, fogInject);
    fogInject.storageBuffers.push_back({5, BufferAccess::StorageRead});
    registerComputePass(fogDirectionalInject, fogInject);
    registerFogClustered(fogClusteredDirectionalInject, fogLocalShadowsDirectionalInject, fogInject);
    fogInject.sampledTextureSlots.push_back(6);
    registerComputePass(fogShadowedInject, fogInject);
    registerFogClustered(fogClusteredShadowedInject, fogLocalShadowsCombinedInject, std::move(fogInject));
    ComputeShaderPassDesc fogSeed{"resources/shaders/froxel_fog.comp", {},
        {{1, TextureFormat::RGBA16_Float, TextureAccess::StorageRead, TextureKind::ThreeD},
            {2, TextureFormat::RGBA16_Float, TextureAccess::StorageWrite, TextureKind::ThreeD}}};
    registerComputePass(fogSeedHistory, fogSeed);
    auto fogIntegrate = fogSeed;
    fogIntegrate.storageBuffers.push_back({0, BufferAccess::StorageRead});
    registerComputePass(FroxelFogIntegrateShaderName(), fogIntegrate);
    registerPass(FroxelFogDebugShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/froxel_fog_debug.frag", ""});
    fogIntegrate.storageBuffers.push_back({4, BufferAccess::StorageRead});
    fogIntegrate.storageImages.push_back({3, TextureFormat::RGBA16_Float, TextureAccess::StorageRead, TextureKind::ThreeD});
    registerComputePass(fogReprojectHistory, std::move(fogIntegrate));
}

void ShaderLibrary::registerTechnique(const ShaderTechniqueDesc& technique) {
    if (technique.name.empty() || technique.passes.empty()) {
        Logger::Error("Register technique rejected invalid description. name=" + technique.name);
        return;
    }
    techniques_[technique.name] = technique;
    stats_.techniqueCount = techniques_.size();
    Logger::Info("Register shader technique. name=" + technique.name +
        ", passes=" + std::to_string(technique.passes.size()));
}

void ShaderLibrary::registerPass(const std::string& techniqueName, ShaderPassType pass, const ShaderPassDesc& desc) {
    if (techniqueName.empty() || desc.vertexPath.empty() || desc.fragmentPath.empty()) {
        Logger::Error("Register shader pass rejected invalid description. technique=" + techniqueName);
        return;
    }
    ShaderTechniqueDesc& technique = techniques_[techniqueName];
    technique.name = techniqueName;
    technique.passes[passKey(pass)] = desc;
    stats_.techniqueCount = techniques_.size();
}

bool ShaderLibrary::registerComputePass(const std::string& name, ComputeShaderPassDesc desc) {
    if (name.empty() || desc.sourcePath.empty()) return false;
    auto& pass = computePasses_[name];
    pass.source = std::move(desc);
    for (auto& variant : pass.variants) variant.second.dirty = true;
    return true;
}

std::shared_ptr<const ComputePipeline> ShaderLibrary::getComputePass(const ShaderHandle& handle) {
    const auto* record = resolveComputeProgram(handle);
    return record ? record->pipeline : nullptr;
}

std::optional<ClusterLightBuildPrograms> ShaderLibrary::getClusterLightBuildPrograms() {
    const auto* count = resolveComputeProgram(ShaderHandle(ClusterLightCountShaderName(), {"ENGINE_CLUSTER_COUNT"}));
    const auto* prefix = resolveComputeProgram(ShaderHandle(ClusterLightPrefixShaderName(), {"ENGINE_CLUSTER_PREFIX"}));
    const auto* fill = resolveComputeProgram(ShaderHandle(ClusterLightFillShaderName(), {"ENGINE_CLUSTER_FILL"}));
    if (!count || !prefix || !fill || !count->pipeline || !prefix->pipeline || !fill->pipeline ||
        count->clusterAddressContract.empty() || count->compiledSource != prefix->compiledSource ||
        count->compiledSource != fill->compiledSource || count->clusterAddressContract != prefix->clusterAddressContract ||
        count->clusterAddressContract != fill->clusterAddressContract) return {};
    return ClusterLightBuildPrograms{count->pipeline, prefix->pipeline, fill->pipeline, count->clusterAddressContract};
}

std::optional<FroxelFogPrograms> ShaderLibrary::getFroxelFogPrograms(FroxelFogInjection injection,
    const std::string& clusterAddressContract, bool sampleLocalShadows) {
    const bool clusteredLocalLights = !clusterAddressContract.empty();
    if (sampleLocalShadows && !clusteredLocalLights) return {};
    const ShaderHandle compositeHandle(AnalyticFogShaderName(), {"ENGINE_FROXEL_FOG"});
    const auto composite = getPassStrict(compositeHandle, ShaderPassType::Forward);
    if (!composite) return {};
    const auto& graphics = programs_.at(buildProgramKey(compositeHandle.name, ShaderPassType::Forward, compositeHandle.defines));
    ShaderHandle injectHandle(clusteredLocalLights ? fogClusteredInject : FroxelFogInjectShaderName(), {"ENGINE_FOG_INJECT"});
    if (clusteredLocalLights) injectHandle.defines.emplace_back("ENGINE_FOG_CLUSTERED");
    if (injection == FroxelFogInjection::Directional) {
        injectHandle.name = clusteredLocalLights ? fogClusteredDirectionalInject : fogDirectionalInject;
        injectHandle.defines.emplace_back("ENGINE_FOG_DIRECTIONAL");
    } else if (injection == FroxelFogInjection::DirectionalShadowed) {
        injectHandle.name = clusteredLocalLights ? fogClusteredShadowedInject : fogShadowedInject;
        injectHandle.defines.emplace_back("ENGINE_FOG_DIRECTIONAL");
        injectHandle.defines.emplace_back("ENGINE_FOG_DIRECTIONAL_SHADOWS");
    }
    if (sampleLocalShadows) {
        switch (injection) {
        case FroxelFogInjection::Medium: injectHandle.name = fogLocalShadowsInject; break;
        case FroxelFogInjection::Directional: injectHandle.name = fogLocalShadowsDirectionalInject; break;
        case FroxelFogInjection::DirectionalShadowed: injectHandle.name = fogLocalShadowsCombinedInject; break;
        }
        injectHandle.defines.emplace_back("ENGINE_FOG_LOCAL_SHADOWS");
    }
    const auto* inject = resolveComputeProgram(injectHandle);
    const auto* integrate = resolveComputeProgram(ShaderHandle(FroxelFogIntegrateShaderName(), {"ENGINE_FOG_INTEGRATE"}));
    if (!inject || !inject->pipeline || !integrate || !integrate->pipeline ||
        inject->compiledSource != integrate->compiledSource || graphics.fogContract.empty() ||
        graphics.fogContract != inject->fogContract || graphics.fogContract != integrate->fogContract ||
        (clusteredLocalLights && clusterAddressContract != inject->clusterAddressContract)) return {};
    return FroxelFogPrograms{inject->pipeline, integrate->pipeline, composite};
}

FroxelTemporalPrograms ShaderLibrary::getFroxelTemporalPrograms() {
    const auto* integrate = resolveComputeProgram(ShaderHandle(FroxelFogIntegrateShaderName(), {"ENGINE_FOG_INTEGRATE"}));
    if (!integrate || !integrate->pipeline) return {};
    const auto compatible = [&](const char* name, const char* define) -> std::shared_ptr<const ComputePipeline> {
        const auto* record = resolveComputeProgram(ShaderHandle(name, {define}));
        return record && record->compiledSource == integrate->compiledSource && record->fogContract == integrate->fogContract
            ? record->pipeline : nullptr;
    };
    return {compatible(fogSeedHistory, "ENGINE_FOG_SEED"), compatible(fogReprojectHistory, "ENGINE_FOG_REPROJECT")};
}

std::shared_ptr<Shader> ShaderLibrary::getSceneGradeToneMap(const ShaderHandle& handle) {
    if (handle.name != ToneMapShaderName()) return {};
    constexpr auto pass = ShaderPassType::Forward;
    const ShaderHandle bakeHandle(SceneGradeBakeShaderName());
    const auto bake = getPassStrict(bakeHandle, pass);
    const ShaderHandle gradeHandle(sceneGradeToneMapName, handle.defines);
    const auto toneMap = getPassStrict(gradeHandle, pass);
    return bake && toneMap && matchingSharedFragment(bakeHandle, gradeHandle) ? toneMap : nullptr;
}

DepthOfFieldPrograms ShaderLibrary::getDepthOfFieldPrograms(bool exportCoc) {
    constexpr auto pass = ShaderPassType::Forward;
    const ShaderHandle layerHandle(dofLayersName);
    const auto layers = getPassStrict(layerHandle, pass);
    const auto expandNear = getPassStrict(ShaderHandle(dofExpandNearName), pass);
    const auto gather = getPassStrict(ShaderHandle(dofGatherName), pass);
    if (!layers || !expandNear || !gather) return {};

    ShaderHandle compositeHandle(dofCompositeName);
    const auto loadComposite = [&]() -> std::shared_ptr<Shader> {
        const auto program = getPassStrict(compositeHandle, pass);
        return program && matchingSharedFragment(layerHandle, compositeHandle) ? program : nullptr;
    };
    if (exportCoc) {
        compositeHandle.defines.emplace_back("ENGINE_DOF_COC");
        if (const auto program = loadComposite()) return {layers, expandNear, gather, program, true};
        compositeHandle.defines.clear();
    }
    if (const auto program = loadComposite()) return {layers, expandNear, gather, program, false};
    return {};
}

bool ShaderLibrary::matchingSharedFragment(const ShaderHandle& producer, const ShaderHandle& consumer) const {
    constexpr auto pass = ShaderPassType::Forward;
    const auto& source = programs_.at(buildProgramKey(producer.name, pass, producer.defines));
    const auto& target = programs_.at(buildProgramKey(consumer.name, pass, consumer.defines));
    // 只对成功发布时的共享片元包含展开内容配对，失败的编辑不替换快照。
    return !source.sharedFragmentSource.empty() && source.sharedFragmentSource == target.sharedFragmentSource &&
        source.sharedFragmentRevision == source.shader->programRevision() &&
        target.sharedFragmentRevision == target.shader->programRevision();
}

const ShaderLibrary::ComputeProgramRecord* ShaderLibrary::resolveComputeProgram(const ShaderHandle& handle) {
    const auto found = computePasses_.find(handle.name);
    if (found == computePasses_.end() || !renderContext_.computeCapabilities()) return {};
    auto& pass = found->second;
    auto defines = handle.defines;
    normalizeDefines(defines);
    auto& variant = pass.variants[defines];
    const auto path = resolvePath(pass.source.sourcePath);
    if (variant.dirty || variant.attemptedPath != path) compileComputeRecord(handle.name, pass.source, defines, path, variant);
    return &variant;
}

std::shared_ptr<Shader> ShaderLibrary::get(const ShaderHandle& handle) {
    return getPass(handle, ShaderPassType::Forward);
}

std::shared_ptr<Shader> ShaderLibrary::getOrCreate(const std::string& name) {
    ShaderPassType pass = ShaderPassType::Forward;
    if (name == DepthOnlyShaderName()) pass = ShaderPassType::Shadow;
    else if (name == LightDebugShaderName()) pass = ShaderPassType::Debug;
    return getPass(ShaderHandle(name), pass);
}

std::shared_ptr<Shader> ShaderLibrary::getPass(const ShaderHandle& handle, ShaderPassType pass,
    const std::vector<std::string>& defines) {
    ShaderHandle requested = handle;
    if (!requested.isValid()) {
        requested.name = DefaultLitShaderName();
    }
    auto shader = findPass(requested, pass, defines);
    if (shader || requested.name == DefaultLitShaderName()) {
        return shader;
    }
    Logger::Warn("Shader pass unavailable. technique=" + requested.name + ", pass=" + passName(pass) +
        ", fallback=" + DefaultLitShaderName());
    requested.name = DefaultLitShaderName();
    return findPass(requested, ShaderPassType::Forward, defines);
}

std::shared_ptr<Shader> ShaderLibrary::getPassStrict(const ShaderHandle& handle, ShaderPassType pass,
    const std::vector<std::string>& defines) {
    return handle.isValid() ? findPass(handle, pass, defines) : nullptr;
}

std::shared_ptr<Shader> ShaderLibrary::getClusteredLightingVariant(const ShaderHandle& handle,
    const std::string& clusterAddressContract) {
    constexpr auto pass = ShaderPassType::Forward;
    if (handle.name != DefaultLitShaderName() || !getPassStrict(handle, pass)) return nullptr;
    auto variant = handle;
    variant.defines.emplace_back("ENGINE_CLUSTERED_LIGHTS");
    auto shader = getPassStrict(variant, pass);
    if (!shader) return nullptr;

    const auto& base = programs_.at(buildProgramKey(handle.name, pass, handle.defines));
    const auto& clustered = programs_.at(buildProgramKey(variant.name, pass, variant.defines));
    const auto* layout = shader->programLayout();
    if (base.compiledSources != clustered.compiledSources || !layout ||
        (!clusterAddressContract.empty() && clustered.clusterAddressContract != clusterAddressContract)) return nullptr;
    const auto& storage = layout->fragmentStorageBuffers;
    if (storage.size() != 4) return nullptr;
    constexpr std::string_view blocks[]{"ClusterParameters", "ClusterLights", "ClusterSpans", "ClusterIndices"};
    for (std::uint32_t slot = 0; slot < storage.size(); ++slot) {
        if (std::none_of(storage.begin(), storage.end(), [&](const auto& block) {
            return block.binding == slot && block.name == blocks[slot];
        })) return nullptr;
    }
    return shader;
}

std::shared_ptr<Shader> ShaderLibrary::getWeightedTransparencyVariant(const ShaderHandle& handle, bool clustered,
    const std::string& clusterAddressContract) {
    if (clustered && clusterAddressContract.empty()) return nullptr;
    constexpr auto pass = ShaderPassType::Forward;
    if (handle.name != DefaultLitShaderName() || !getPassStrict(handle, pass)) return nullptr;
    const auto& base = programs_.at(buildProgramKey(handle.name, pass, handle.defines));
    if (!base.source.supportsWeightedTransparency) return nullptr;
    auto variant = handle;
    variant.defines.emplace_back("ENGINE_WEIGHTED_TRANSPARENCY");
    auto shader = getPassStrict(variant, pass);
    if (!shader) return nullptr;
    const auto& weighted = programs_.at(buildProgramKey(variant.name, pass, variant.defines));
    if (!weighted.source.supportsWeightedTransparency || base.compiledSources != weighted.compiledSources) return nullptr;
    return clustered ? getClusteredLightingVariant(variant, clusterAddressContract) : shader;
}

std::shared_ptr<Shader> ShaderLibrary::getFoggedForwardVariant(const ShaderHandle& handle, bool weighted, bool clustered,
    const std::string& clusterAddressContract, const Shader* froxelComposite, bool glass) {
    constexpr auto pass = ShaderPassType::Forward;
    if (handle.name != DefaultLitShaderName() || !getPassStrict(handle, pass)) return {};
    auto variant = handle;
    variant.defines.emplace_back(froxelComposite ? "ENGINE_TRANSPARENT_FROXEL_FOG" : "ENGINE_TRANSPARENT_ANALYTIC_FOG");
    if (glass) variant.defines.emplace_back("ENGINE_TRANSPARENT_GLASS_FOG");
    std::shared_ptr<Shader> shader;
    if (weighted) shader = getWeightedTransparencyVariant(variant, clustered, clusterAddressContract);
    else if (clustered) shader = getClusteredLightingVariant(variant, clusterAddressContract);
    else shader = getPassStrict(variant, pass);
    if (!shader) return {};
    const auto* layout = shader->programLayout();
    if (!layout) return {};
    const auto fogBlock = std::find_if(layout->blocks.begin(), layout->blocks.end(), [](const auto& block) {
        return block.name == "TransparentFog" && (block.activeStages & shaderStageMask(GraphicsShaderStage::Fragment));
    });
    if (fogBlock == layout->blocks.end()) return {};

    // 热重载后从实际布局核对按名称上传的参数，避免新程序静默使用零值。
    const auto hasMember = [&](std::string_view name, ShaderScalarType scalar, std::uint32_t components = 1,
                               std::uint32_t columns = 1) {
        return std::any_of(fogBlock->members.begin(), fogBlock->members.end(), [&](const auto& member) {
            return member.name == name && member.type.scalar == scalar && member.type.components == components &&
                member.type.columns == columns && member.arrayCount == 1 &&
                (columns == 1 || (!member.rowMajor && member.matrixStride == sizeof(float) * components));
        });
    };
    using Scalar = ShaderScalarType;
    if (!hasMember("fragmentFogMaxDistance", Scalar::Float)) return {};
    if ((froxelComposite || glass) && (!hasMember("fragmentFogExtent", Scalar::Float, 2) ||
        !hasMember("fragmentFogInverseProjection", Scalar::Float, 4, 4))) return {};
    if (froxelComposite) {
        if (!hasMember("fragmentFogTileSize", Scalar::Int) ||
            !hasMember("fragmentFogNearDistance", Scalar::Float) ||
            !hasMember("fragmentFogInterpolateIntegrated", Scalar::Int)) return {};
        const auto readsVolume = [&](std::string_view name) {
            return std::any_of(layout->samplers.begin(), layout->samplers.end(), [&](const auto& sampler) {
                return sampler.name == name && sampler.kind == TextureKind::ThreeD && sampler.bindings.size() == 1;
            });
        };
        if (!readsVolume("fragmentIntegratedFog") || !readsVolume("fragmentFogMedium")) return {};
    } else if (!hasMember("fragmentFogColor", Scalar::Float, 3) ||
        !hasMember("fragmentFogLogEyeExtinction", Scalar::Float) ||
        !hasMember("fragmentFogHeightFalloff", Scalar::Float)) {
        return {};
    }
    if (weighted) variant.defines.emplace_back("ENGINE_WEIGHTED_TRANSPARENCY");
    if (clustered) variant.defines.emplace_back("ENGINE_CLUSTERED_LIGHTS");
    const auto& base = programs_.at(buildProgramKey(handle.name, pass, handle.defines));
    const auto& fogged = programs_.at(buildProgramKey(variant.name, pass, variant.defines));
    if (base.compiledSources != fogged.compiledSources) return {};
    const auto compositeDefines = froxelComposite ? std::vector<std::string>{"ENGINE_FROXEL_FOG"} : std::vector<std::string>{};
    const auto composite = programs_.find(buildProgramKey(AnalyticFogShaderName(), pass, compositeDefines));
    if (composite == programs_.end() || (froxelComposite && composite->second.shader.get() != froxelComposite) ||
        fogged.fogContract.empty() || fogged.fogContract != composite->second.fogContract) return {};
    return shader;
}

std::shared_ptr<Shader> ShaderLibrary::getScreenSpaceReflectionCountVariant(std::uint32_t tileSize) {
    constexpr auto pass = ShaderPassType::Forward;
    const ShaderHandle trace(ScreenSpaceReflectionShaderName());
    if (!getPassStrict(trace, pass)) return nullptr;
    const ShaderHandle count(trace.name, {"ENGINE_SSR_COUNT_TILE " + std::to_string(tileSize)});
    const auto shader = getPassStrict(count, pass);
    if (!shader) return nullptr;

    const auto& traceProgram = programs_.at(buildProgramKey(trace.name, pass, trace.defines));
    const auto& countProgram = programs_.at(buildProgramKey(count.name, pass, count.defines));
    return traceProgram.compiledSources == countProgram.compiledSources ? shader : nullptr;
}

std::uint64_t ShaderLibrary::standardShadowRevision(const Shader& program) const {
    static const ShaderHandle handle(DepthOnlyShaderName());
    return standardShadowRevision(program, handle);
}

std::uint64_t ShaderLibrary::standardShadowRevision(const Shader& program, const ShaderHandle& handle) const {
    auto defines = handle.defines;
    normalizeDefines(defines);
    const auto key = buildProgramKey(handle.name, ShaderPassType::Shadow, defines);
    const auto record = programs_.find(key);
    const auto revision = program.programRevision();
    if (record == programs_.end() || record->second.shader.get() != &program ||
        record->second.standardShadowRevision != revision) return 0;
    return revision;
}

std::shared_ptr<Shader> ShaderLibrary::getRigidVelocityVariant(const ShaderHandle& forward) {
    return getSurfaceVariant(forward, SurfaceShaderVariant::RigidVelocity);
}

std::shared_ptr<Shader> ShaderLibrary::getSurfaceVariant(const ShaderHandle& forward, SurfaceShaderVariant requested,
    bool* carriesPreviousDepth, std::uint64_t* standardVelocityRevision) {
    if (standardVelocityRevision) *standardVelocityRevision = 0;
    if (carriesPreviousDepth) *carriesPreviousDepth = false;
    const bool motion = requested == SurfaceShaderVariant::RigidVelocity;
    const bool reflection = requested == SurfaceShaderVariant::ReflectionTerms;
    if (reflection && forward.name != DefaultLitShaderName()) return nullptr;
    const auto supports = [motion, reflection](const ShaderPassDesc& source) {
        if (reflection) return source.supportsReflectionTerms;
        return motion ? source.supportsRigidVelocity : source.supportsNormalRoughness;
    };
    const auto pass = ShaderPassType::Forward;
    if (!getPassStrict(forward, pass)) return nullptr;
    const auto& base = programs_.at(buildProgramKey(forward.name, pass, forward.defines));
    if (!supports(base.source)) return nullptr;

    auto handle = forward;
    if (motion) {
        const auto& unused = base.source.unusedVelocityDefines;
        auto& defines = handle.defines;
        defines.erase(std::remove_if(defines.begin(), defines.end(), [&](const std::string& define) {
            return std::find(unused.begin(), unused.end(), define) != unused.end();
        }), defines.end());
    }
    handle.defines.emplace_back(motion ? "ENGINE_RIGID_VELOCITY" : reflection ? "ENGINE_REFLECTION_TERMS" : "ENGINE_NORMAL_ROUGHNESS");
    auto shader = getPassStrict(handle, pass);
    if (!shader) return nullptr;
    const auto& variant = programs_.at(buildProgramKey(handle.name, pass, handle.defines));
    if (!supports(variant.source) || base.compiledSources != variant.compiledSources) return nullptr;
    if (carriesPreviousDepth) *carriesPreviousDepth = motion && base.source.supportsPreviousViewDepth && variant.source.supportsPreviousViewDepth;
    if (motion && standardVelocityRevision && variant.standardVelocityRevision == shader->programRevision())
        *standardVelocityRevision = variant.standardVelocityRevision;
    return shader;
}

std::shared_ptr<Shader> ShaderLibrary::findPass(const ShaderHandle& handle, ShaderPassType pass,
    const std::vector<std::string>& defines) {
    std::vector<std::string> resolvedDefines = handle.defines;
    resolvedDefines.insert(resolvedDefines.end(), defines.begin(), defines.end());
    normalizeDefines(resolvedDefines);
    const std::string& techniqueName = handle.name;
    const std::string key = buildProgramKey(techniqueName, pass, resolvedDefines);
    auto existing = programs_.find(key);
    if (existing != programs_.end()) {
        return existing->second.shader->isValid() ? existing->second.shader : nullptr;
    }

    return createProgram(techniqueName, pass, resolvedDefines);
}

std::shared_ptr<Shader> ShaderLibrary::createProgram(const std::string& techniqueName, ShaderPassType pass,
    const std::vector<std::string>& defines) {
    auto techniqueIt = techniques_.find(techniqueName);
    if (techniqueIt == techniques_.end()) {
        Logger::Error("Unknown shader technique. name=" + techniqueName);
        return nullptr;
    }
    auto passIt = techniqueIt->second.passes.find(passKey(pass));
    if (passIt == techniqueIt->second.passes.end()) {
        Logger::Error("Technique has no requested pass. name=" + techniqueName + ", pass=" + passName(pass));
        return nullptr;
    }

    ProgramRecord record;
    record.key = buildProgramKey(techniqueName, pass, defines);
    record.techniqueName = techniqueName;
    record.pass = pass;
    record.source = passIt->second;
    record.defines = defines;
    record.shader = renderContext_.createShader(record.key);
    if (!record.shader) return nullptr;
    const bool valid = compileRecord(record, false);
    const std::string key = record.key;
    const auto& stored = programs_.emplace(key, std::move(record)).first->second;
    return valid ? stored.shader : nullptr;
}

bool ShaderLibrary::compileRecord(ProgramRecord& record, bool isReload) {
    const bool hadProgram = record.shader->isValid();
    const std::string vertexPath = resolvePath(record.source.vertexPath);
    const std::string fragmentPath = resolvePath(record.source.fragmentPath);
    const std::string geometryPath = resolvePath(record.source.geometryPath);
    auto vertex = shader_source::expandIncludes(vertexPath);
    const bool clusterFragment = record.techniqueName == DefaultLitShaderName() &&
        std::find(record.defines.begin(), record.defines.end(), "ENGINE_CLUSTERED_LIGHTS") != record.defines.end();
    const auto hasDefine = [&](const char* define) {
        return std::find(record.defines.begin(), record.defines.end(), define) != record.defines.end();
    };
    const bool opaqueFog = record.techniqueName == AnalyticFogShaderName();
    const bool defaultLit = record.techniqueName == DefaultLitShaderName();
    const bool froxelFog = (opaqueFog && hasDefine("ENGINE_FROXEL_FOG")) ||
        (defaultLit && hasDefine("ENGINE_TRANSPARENT_FROXEL_FOG"));
    const bool fogConsumer = opaqueFog || froxelFog || (defaultLit && hasDefine("ENGINE_TRANSPARENT_ANALYTIC_FOG"));
    const bool sceneGradeProgram = record.techniqueName == SceneGradeBakeShaderName() || record.techniqueName == sceneGradeToneMapName;
    const bool dofDepthProgram = record.techniqueName == dofLayersName || record.techniqueName == dofCompositeName;
    const std::filesystem::path sharedFragment = resolvePath(sceneGradeProgram ? sceneGradeContractPath : (dofDepthProgram ? dofDepthSourcePath : ""));
    const std::filesystem::path clusterLayout = resolvePath(clusterLayoutPath);
    const std::filesystem::path clusterAddress = resolvePath(clusterAddressPath);
    const std::filesystem::path fogContract = resolvePath(froxelFog ? froxelContractPath : analyticFogContractPath);
    std::vector<std::filesystem::path> fragmentContracts;
    if (clusterFragment) {
        fragmentContracts.push_back(clusterLayout);
        fragmentContracts.push_back(clusterAddress);
    }
    if (fogConsumer) fragmentContracts.push_back(fogContract);
    if (!sharedFragment.empty()) fragmentContracts.push_back(sharedFragment);
    auto fragment = shader_source::expandIncludes(fragmentPath, fragmentContracts);
    auto geometry = geometryPath.empty() ? shader_source::ExpandedSource{} : shader_source::expandIncludes(geometryPath);
    // 缺失文件也参与本次依赖快照。它们恢复时可自动重试，并继续保留上次成功的程序。
    record.dependencies = std::move(vertex.dependencies);
    record.dependencies.merge(fragment.dependencies);
    record.dependencies.merge(geometry.dependencies);
    if (!vertex.loaded || !fragment.loaded || (!geometryPath.empty() && !geometry.loaded)) {
        Logger::Error("Shader source load failed. name=" + record.key + ", vertex=" + vertexPath +
            ", fragment=" + fragmentPath + ", geometry=" + geometryPath);
        if (isReload) {
            ++stats_.failedReloads;
        }
        return false;
    }
    if (clusterFragment && !matchesStorageContract(fragment.capturedIncludes.at(clusterLayout), clusterStorageHash)) {
        if (isReload) ++stats_.failedReloads;
        Logger::Warn("Clustered fragment shader rejected incompatible storage layout. name=" + record.key);
        return false;
    }

    const auto* compiledAddress = clusterFragment ? &fragment.capturedIncludes.at(clusterAddress) : nullptr;
    if (compiledAddress && (compiledAddress->size() != 1 || compiledAddress->front().empty())) {
        if (isReload) ++stats_.failedReloads;
        Logger::Warn("Clustered fragment shader rejected missing or repeated address contract. name=" + record.key);
        return false;
    }

    const auto* compiledShared = sharedFragment.empty() ? nullptr : &fragment.capturedIncludes.at(sharedFragment);
    if (compiledShared && (compiledShared->size() != 1 || compiledShared->front().empty())) {
        if (isReload) ++stats_.failedReloads;
        Logger::Warn("Shader rejected missing or repeated shared fragment include. name=" + record.key);
        return false;
    }

    // 比较同源变体时使用展开后、插入变体宏前的版本。成功发布程序时才更新其摘要。
    const std::hash<std::string> hash;
    const std::array sources{hash(vertex.text), hash(fragment.text), hash(geometry.text)};
    auto vertexDefines = record.defines;
    // 仅刚体使用实例数组。速度阶段两组矩阵共 768 个分量，低于 GL 4.2 最低顶点 uniform 限额 1024。
    if (renderContext_.backend() == RenderBackend::OpenGL &&
        (record.techniqueName == DefaultLitShaderName() || record.techniqueName == DepthOnlyShaderName()))
        vertexDefines.emplace_back("ENGINE_RIGID_INSTANCES " + std::to_string(rigidInstanceCapacity));
    const auto vertexSource = injectDefines(vertex.text, vertexDefines);
    const auto fragmentSource = injectDefines(fragment.text, record.defines);
    if (!geometry.text.empty()) geometry.text = injectDefines(geometry.text, record.defines);

    const bool success = record.shader->compileAndReplace(vertexSource.c_str(), fragmentSource.c_str(),
        geometry.text.empty() ? nullptr : geometry.text.c_str());
    if (!success) {
        logSourceDiagnostics(vertex, record.key, "vertex");
        logSourceDiagnostics(fragment, record.key, "fragment");
        logSourceDiagnostics(geometry, record.key, "geometry");
        if (isReload) {
            ++stats_.failedReloads;
        }
        Logger::Error(std::string(hadProgram ? "Shader reload rejected; previous program remains active. name=" :
            "Shader program unavailable. name=") + record.key);
        return false;
    }

    record.compiledSources = sources;
    if (fogConsumer) record.fogContract = std::move(fragment.capturedIncludes.at(fogContract));
    if (compiledAddress) record.clusterAddressContract = compiledAddress->front();
    if (compiledShared) {
        record.sharedFragmentSource = compiledShared->front();
        record.sharedFragmentRevision = record.shader->programRevision();
    }
    const bool deformedShadow = record.techniqueName == DeformedDepthShaderName();
    // 刚体顶点数组的容量宏由引擎插入。只认可没有额外用户宏的刚体程序，按展开后的原文校验。
    const bool standardShadow = record.pass == ShaderPassType::Shadow && geometryPath.empty() &&
        ((record.techniqueName == DepthOnlyShaderName() && record.defines.empty()) || deformedShadow) &&
        matchesStandardShadowSource(vertex.text, fragment.text, deformedShadow);
    record.standardShadowRevision = standardShadow ? record.shader->programRevision() : 0;
    // 校验展开后、注入宏前的源码。更新指纹前须核对速度输出、实例矩阵和不透明片元的材质读取。
    const bool standardVelocity = renderContext_.backend() == RenderBackend::OpenGL &&
        record.pass == ShaderPassType::Forward && record.techniqueName == DefaultLitShaderName() &&
        geometryPath.empty() && record.defines.size() == 1 && record.defines.front() == "ENGINE_RIGID_VELOCITY" &&
        sourceHash(vertex.text) == 0x37248925106862b2ull && sourceHash(fragment.text) == 0xb8cc8e54f1296004ull;
    record.standardVelocityRevision = standardVelocity ? record.shader->programRevision() : 0;
    if (!hadProgram) {
        ++stats_.programCount;
        if (!record.defines.empty()) ++stats_.variantCount;
    }
    if (isReload) {
        ++stats_.successfulReloads;
        Logger::Info("Shader hot reload succeeded. name=" + record.key);
    }
    else {
        Logger::Info("Shader program ready. name=" + record.key + ", vertex=" + vertexPath +
            ", fragment=" + fragmentPath);
    }
    return true;
}

void ShaderLibrary::compileComputeRecord(const std::string& name, const ComputeShaderPassDesc& desc,
    const std::vector<std::string>& defines, const std::string& path, ComputeProgramRecord& record) {
    // 保存本次尝试的文件状态。失败时继续使用旧快照，等文件变化或手动刷新后再试。
    record.attemptedPath = path;
    record.dirty = false;

    const bool clusterBuild = name == ClusterLightCountShaderName() || name == ClusterLightPrefixShaderName() ||
        name == ClusterLightFillShaderName();
    const bool fogClustered = name == fogClusteredInject || name == fogClusteredDirectionalInject || name == fogClusteredShadowedInject ||
        name == fogLocalShadowsInject || name == fogLocalShadowsDirectionalInject || name == fogLocalShadowsCombinedInject;
    const bool fogCompute = name == FroxelFogInjectShaderName() || name == FroxelFogIntegrateShaderName() ||
        name == fogDirectionalInject || name == fogShadowedInject || fogClustered ||
        name == fogSeedHistory || name == fogReprojectHistory;
    const std::filesystem::path fogContract = resolvePath(froxelContractPath);
    const std::filesystem::path fogStorage = resolvePath(fogStoragePath);
    const std::filesystem::path clusterStorage = resolvePath(clusterLayoutPath);
    const std::filesystem::path clusterAddress = resolvePath(clusterAddressPath);
    std::vector<std::filesystem::path> computeContracts;
    if (clusterBuild || fogClustered) {
        computeContracts.push_back(clusterStorage);
        computeContracts.push_back(clusterAddress);
    }
    if (fogCompute) {
        computeContracts.push_back(fogContract);
        computeContracts.push_back(fogStorage);
    }
    auto source = shader_source::expandIncludes(path, computeContracts);
    record.dependencies = std::move(source.dependencies);
    if (!source.loaded) {
        Logger::Error("Compute shader source load failed. name=" + name + ", path=" + path);
        return;
    }
    if ((clusterBuild || fogClustered) && !matchesStorageContract(source.capturedIncludes.at(clusterStorage), clusterStorageHash)) {
        Logger::Warn("Cluster compute shader rejected incompatible storage layout. name=" + name);
        return;
    }
    if (fogCompute && !matchesStorageContract(source.capturedIncludes.at(fogStorage), fogStorageHash)) {
        Logger::Warn("Froxel compute shader rejected incompatible storage layout. name=" + name);
        return;
    }
    const std::string* compiledAddress = nullptr;
    if (clusterBuild || fogClustered) {
        const auto& matches = source.capturedIncludes.at(clusterAddress);
        if (matches.size() != 1 || matches.front().empty()) {
            Logger::Warn("Cluster compute shader rejected missing or repeated address contract. name=" + name);
            return;
        }
        compiledAddress = &matches.front();
    }
    auto candidate = renderContext_.createComputePipeline(
        {name, injectDefines(source.text, defines), desc.storageBuffers, desc.storageImages, desc.sampledTextureSlots});
    if (!candidate) {
        logSourceDiagnostics(source, name, "compute");
        Logger::Error(std::string(record.pipeline ? "Compute shader reload rejected; previous pipeline remains active. name=" :
            "Compute shader pipeline unavailable. name=") + name + ", path=" + path);
        return;
    }
    record.pipeline = std::move(candidate);
    record.compiledSource = std::move(source.text);
    if (fogCompute) record.fogContract = std::move(source.capturedIncludes.at(fogContract));
    if (compiledAddress) record.clusterAddressContract = *compiledAddress;
}

std::shared_ptr<Shader> ShaderLibrary::registerShader(const std::string& name, const char* vertexCode,
    const char* fragmentCode, const char* geometryCode) {
    std::shared_ptr<Shader> shader(renderContext_.createShader(name));
    if (!shader || !shader->compileAndReplace(vertexCode, fragmentCode, geometryCode)) return nullptr;
    ProgramRecord record;
    record.key = name;
    record.techniqueName = name;
    record.shader = shader;
    const auto existing = programs_.find(name);
    if (existing == programs_.end() || !existing->second.shader->isValid()) ++stats_.programCount;
    else if (!existing->second.defines.empty()) --stats_.variantCount;
    programs_[name] = std::move(record);
    return shader;
}

void ShaderLibrary::updateHotReload(bool force) {
    force = force || reloadRequested_;
    reloadRequested_ = false;
    const auto now = std::chrono::steady_clock::now();
    if (!force && lastHotReloadCheck_.time_since_epoch().count() != 0 &&
        std::chrono::duration_cast<std::chrono::milliseconds>(now - lastHotReloadCheck_).count() < 500) {
        return;
    }
    lastHotReloadCheck_ = now;

    shader_source::FileTimes currentTimes;
    for (auto& pair : programs_) {
        ProgramRecord& record = pair.second;
        if (record.source.vertexPath.empty() || record.source.fragmentPath.empty()) continue;
        if (force || shader_source::dependenciesChanged(record.dependencies, currentTimes)) {
            compileRecord(record, true);
        }
    }

    if (computePasses_.empty() || !renderContext_.computeCapabilities()) return;
    for (auto& [name, pass] : computePasses_) {
        const auto path = resolvePath(pass.source.sourcePath);
        for (auto& [defines, variant] : pass.variants) {
            if (force || variant.dirty || variant.attemptedPath != path ||
                shader_source::dependenciesChanged(variant.dependencies, currentTimes)) {
                compileComputeRecord(name, pass.source, defines, path, variant);
            }
        }
    }
}

ShaderLibraryStats ShaderLibrary::getStats() const {
    ShaderLibraryStats result = stats_;
    result.techniqueCount = techniques_.size();
    return result;
}

std::string ShaderLibrary::resolvePath(const std::string& path) const {
    if (path.empty()) return "";
    std::string normalized = path;
    std::replace(normalized.begin(), normalized.end(), '\\', '/');
    const std::filesystem::path source(normalized);
    return (std::filesystem::path(rootPath_) / source).lexically_normal().generic_string();
}

std::string ShaderLibrary::buildProgramKey(const std::string& techniqueName, ShaderPassType pass,
    std::vector<std::string> defines) {
    normalizeDefines(defines);
    std::string key = techniqueName + "#" + passName(pass);
    for (const std::string& define : defines) key += "+" + define;
    return key;
}

NAMESPACE_END
