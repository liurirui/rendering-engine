#pragma once

#include "ShaderIncludes.h"
#include <Base/Constants.h>
#include <RHI/ComputePipeline.h>
#include <chrono>
#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

NAMESPACE_START

class Shader;
class RenderContext;

enum class FroxelFogInjection { Medium, Directional, DirectionalShadowed };

struct ClusterLightBuildPrograms {
    std::shared_ptr<const ComputePipeline> count;
    std::shared_ptr<const ComputePipeline> prefix;
    std::shared_ptr<const ComputePipeline> fill;
    std::string addressContract; // 三个已编译程序共用的簇坐标约定。
};

struct FroxelTemporalPrograms {
    std::shared_ptr<const ComputePipeline> seed;
    std::shared_ptr<const ComputePipeline> reproject;
};

struct FroxelFogPrograms {
    std::shared_ptr<const ComputePipeline> inject;
    std::shared_ptr<const ComputePipeline> integrate;
    std::shared_ptr<Shader> composite;
};

struct ShaderHandle {
    std::string name;
    std::vector<std::string> defines;

    ShaderHandle() = default;
    explicit ShaderHandle(std::string shaderName) : name(std::move(shaderName)) {}
    ShaderHandle(std::string shaderName, std::vector<std::string> shaderDefines)
        : name(std::move(shaderName)), defines(std::move(shaderDefines)) {}
    bool isValid() const { return !name.empty(); }
};

enum class ShaderPassType {
    Forward,
    Shadow,
    Debug
};

enum class SurfaceShaderVariant { RigidVelocity, NormalRoughness, ReflectionTerms, ReflectionWithNormals, VelocityWithNormals };

struct ShaderPassDesc {
    std::string vertexPath;
    std::string fragmentPath;
    std::string geometryPath;
    // 同一组源码实现 ENGINE_RIGID_VELOCITY 的位置、遮罩和输出约定时启用。
    bool supportsRigidVelocity = false;
    bool supportsNormalRoughness = false;
    // 速度变体在有效位附件的 GBA 中按高位在先保存前视空间正向深度的高 24 位。
    bool supportsPreviousViewDepth = false;
    // 由 technique 声明在速度变体中没有作用的宏。宿主注册的变体默认保留传入宏。
    std::vector<std::string> unusedVelocityDefines;
    // ENGINE_REFLECTION_TERMS 的位置 0 和 1 分别输出线性探针镜面光和 BRDF 响应，均含材质 AO。
    bool supportsReflectionTerms = false;
    // ENGINE_WEIGHTED_TRANSPARENCY 为加权透明阶段写出 HDR、泛光和累计光学深度。
    bool supportsWeightedTransparency = false;
    // 同时开启两个表面宏时，位置 2 额外写出八面体法线、粗糙度和有效位。
    bool supportsReflectionWithNormals = false;
};

struct ComputeShaderPassDesc {
    std::string sourcePath;
    std::vector<ComputeBufferSlot> storageBuffers;
    std::vector<ComputeStorageImageSlot> storageImages;
    std::vector<std::uint32_t> sampledTextureSlots;
};

struct ShaderTechniqueDesc {
    std::string name;
    std::unordered_map<int, ShaderPassDesc> passes;
};

struct ShaderLibraryStats {
    size_t techniqueCount = 0;
    size_t programCount = 0;
    size_t variantCount = 0;
    size_t sourceExpansions = 0; // 实际展开源码的次数，不含不同宏变体复用。
    size_t successfulReloads = 0;
    size_t failedReloads = 0;
};

struct DepthOfFieldPrograms {
    std::shared_ptr<Shader> layers;
    std::shared_ptr<Shader> expandNear;
    std::shared_ptr<Shader> gather;
    std::shared_ptr<Shader> composite;
    bool exportsCoc = false;
};

class ShaderLibrary {
public:
    explicit ShaderLibrary(RenderContext& context) : renderContext_(context) {}
    static constexpr std::uint32_t rigidInstanceCapacity = 24;
    static const char* DefaultLitShaderName();
    static const char* ToonOutlineEdgeShaderName();
    static const char* ToonOutlineCompositeShaderName();
    static const char* DepthOnlyShaderName();
    static const char* DeformedDepthShaderName();
    static const char* LightDebugShaderName();
    static const char* ScreenShaderName();
    static const char* OpaqueColorCopyShaderName();
    static const char* ScreenSpaceAoShaderName();
    static const char* GtaoShaderName();
    static const char* SceneDepthHierarchyShaderName();
    static const char* SceneTransmissionInputShaderName();
    static const char* WeightedTransparencyCompositeShaderName();
    static const char* SceneDepthReduceShaderName();
    static const char* SceneColorReduceShaderName();
    static const char* ScreenSpaceReflectionShaderName();
    static const char* ScreenSpaceReflectionCompositeShaderName();
    static const char* ScreenSpaceReflectionReduceShaderName();
    static const char* AnalyticFogShaderName();
    static const char* FroxelFogInjectShaderName();
    static const char* FroxelFogIntegrateShaderName();
    static const char* FroxelFogDebugShaderName();
    static const char* ToneMapShaderName();
    static const char* SceneGradeBakeShaderName();
    static const char* SceneGradeCopyShaderName();
    static const char* DisplayLensShaderName();
    static const char* ExposureAdaptShaderName();
    static const char* LuminanceClearShaderName();
    static const char* ClusterLightCountShaderName();
    static const char* ClusterLightPrefixShaderName();
    static const char* ClusterLightFillShaderName();
    static const char* LuminanceHistogramShaderName();
    static const char* LuminanceSampledHistogramShaderName();
    static const char* LuminanceReduceShaderName();
    static const char* LuminanceRasterShaderName();
    static const char* FxaaShaderName();
    static const char* SmaaShaderName();
    static const char* SceneHistoryShaderName();
    static const char* HistoryReprojectionShaderName();
    static const char* HistoryDepthTestShaderName();
    static const char* HistoryColorClipShaderName();
    static const char* TemporalPhaseShaderName();
    static const char* TemporalResolveShaderName();
    static const char* TemporalSceneColorShaderName();
    static const char* ExternalReactiveMaskShaderName();
    static const char* TemporalDebugShaderName();
    static const char* ForegroundMotionShaderName();
    static const char* PostProcessShaderName();
    static const char* IBLShaderName();

    void setRootPath(std::string rootPath);
    void registerTechnique(const ShaderTechniqueDesc& technique);
    void registerPass(const std::string& techniqueName, ShaderPassType pass, const ShaderPassDesc& desc);
    bool registerComputePass(const std::string& name, ComputeShaderPassDesc desc);

    std::shared_ptr<Shader> get(const ShaderHandle& handle);
    std::shared_ptr<Shader> getOrCreate(const std::string& name);
    std::shared_ptr<Shader> getPass(const ShaderHandle& handle, ShaderPassType pass,
        const std::vector<std::string>& defines = {});

    std::shared_ptr<Shader> getPassStrict(const ShaderHandle& handle, ShaderPassType pass,
        const std::vector<std::string>& defines = {});
    // 仅返回内建深度阶段由本库发布且遵守标准深度输入约定的当前程序代际。
    std::uint64_t standardShadowRevision(const Shader& program) const;
    std::uint64_t standardShadowRevision(const Shader& program, const ShaderHandle& handle) const;
    // 返回本次编译的管线快照。成功热重载后，后续查询获得新快照，已借出的管线仍可使用。
    std::shared_ptr<const ComputePipeline> getComputePass(const ShaderHandle& handle);
    // 从同一展开源码取得 Count/Prefix/Fill 及成功编译时的地址约定。
    std::optional<ClusterLightBuildPrograms> getClusterLightBuildPrograms();
    // 注入、积分和合成必须使用同一版雾深度约定。传入灯表地址约定时，局部光注入须与生产端匹配。
    std::optional<FroxelFogPrograms> getFroxelFogPrograms(FroxelFogInjection injection = FroxelFogInjection::Medium,
        const std::string& clusterAddressContract = {}, bool sampleLocalShadows = false);
    FroxelTemporalPrograms getFroxelTemporalPrograms();
    // 只返回与当前烘焙程序使用同一版 shaper 的显示变体。
    std::shared_ptr<Shader> getSceneGradeToneMap(const ShaderHandle& handle);
    DepthOfFieldPrograms getDepthOfFieldPrograms(bool exportCoc);
    // 自定义材质技术继续使用原始前向程序。内建材质变体必须匹配当前固定光照程序的源码和存储布局。
    std::shared_ptr<Shader> getClusteredLightingVariant(const ShaderHandle& handle, const std::string& clusterAddressContract);
    std::shared_ptr<Shader> getWeightedTransparencyVariant(const ShaderHandle& handle, bool clustered,
        const std::string& clusterAddressContract = {});
    std::shared_ptr<Shader> getFoggedForwardVariant(const ShaderHandle& handle, bool weighted, bool clustered,
        const std::string& clusterAddressContract, const Shader* froxelComposite, bool glass = false);
    // 计数变体必须与当前追踪程序使用同一版展开源码。
    std::shared_ptr<Shader> getScreenSpaceReflectionCountVariant(std::uint32_t tileSize);
    std::shared_ptr<Shader> getRigidVelocityVariant(const ShaderHandle& forward);
    // 仅已核验的 OpenGL 刚体速度程序返回非零版次。执行前须再次核对程序版次。
    std::shared_ptr<Shader> getSurfaceVariant(const ShaderHandle& forward, SurfaceShaderVariant requested,
        bool* carriesPreviousDepth = nullptr, std::uint64_t* standardVelocityRevision = nullptr);

    // 保留内存源码注册接口，供 IBL 或未来运行时生成 Shader 使用。
    std::shared_ptr<Shader> registerShader(const std::string& name, const char* vertexCode,
        const char* fragmentCode, const char* geometryCode = nullptr);

    void updateHotReload(bool force = false);
    void requestReload() { reloadRequested_ = true; }
    ShaderLibraryStats getStats() const;

private:
    struct ProgramRecord {
        std::string key;
        std::string techniqueName;
        ShaderPassType pass = ShaderPassType::Forward;
        ShaderPassDesc source;
        std::vector<std::string> defines;
        std::shared_ptr<Shader> shader;
        shader_source::FileTimes dependencies;
        // 最近一次成功编译的展开源码摘要，防止热重载失败时配对到另一版变体。
        std::array<std::size_t, 3> compiledSources{};
        std::vector<std::string> fogContract;
        std::string clusterAddressContract;
        std::string sharedFragmentSource;
        std::uint64_t sharedFragmentRevision = 0;
        std::uint64_t standardShadowRevision = 0;
        std::uint64_t standardVelocityRevision = 0;
        // 只有已核验的内置表面程序支持三附件布局。宿主替换程序后恢复两个独立阶段。
        std::uint64_t standardSurfaceRevision = 0;
    };

    struct ComputeProgramRecord {
        std::shared_ptr<const ComputePipeline> pipeline;
        std::string compiledSource;
        std::vector<std::string> fogContract;
        std::string clusterAddressContract;
        std::string attemptedPath;
        shader_source::FileTimes dependencies;
        bool dirty = true;
    };

    struct ComputePassRecord {
        ComputeShaderPassDesc source;
        std::map<std::vector<std::string>, ComputeProgramRecord> variants;
    };

    // 只借用当前库中有效的程序记录。插入其他变体不会使记录失效，配对时直接读取成功编译的快照。
    const ProgramRecord* resolveProgram(const ShaderHandle& handle, ShaderPassType pass = ShaderPassType::Forward,
        const std::vector<std::string>& defines = {});
    const ProgramRecord* resolveLightingVariant(const ShaderHandle& handle, bool weighted, bool clustered,
        const std::string& clusterAddressContract);
    void registerBuiltinTechniques();
    // 宏在展开后注入。不同阶段要求捕获的共享代码段可能不同，也要计入键。
    using SourceKey = std::pair<std::filesystem::path, std::vector<std::filesystem::path>>;
    std::map<SourceKey, shader_source::ExpandedSource> sources_;
    const shader_source::ExpandedSource& sourceFor(const std::string& path,
        const std::vector<std::filesystem::path>& captures = {});

    struct FragmentIncludes;
    FragmentIncludes fragmentIncludes(const ProgramRecord& record) const;
    bool compileRecord(ProgramRecord& record, bool isReload);
    static bool matchingSharedFragment(const ProgramRecord& source, const ProgramRecord& target);
    const ComputeProgramRecord* resolveComputeProgram(const ShaderHandle& handle);
    void compileComputeRecord(const std::string& name, const ComputeShaderPassDesc& desc,
        const std::vector<std::string>& defines, const std::string& path, ComputeProgramRecord& record);
    std::string resolvePath(const std::string& path) const;

    RenderContext& renderContext_;
    std::string rootPath_;
    bool builtinsRegistered_ = false;
    std::unordered_map<std::string, ShaderTechniqueDesc> techniques_;
    std::unordered_map<std::string, ProgramRecord> programs_;
    std::unordered_map<std::string, ComputePassRecord> computePasses_;
    ShaderLibraryStats stats_;
    std::chrono::steady_clock::time_point lastHotReloadCheck_{};
    bool reloadRequested_ = false;
};

NAMESPACE_END
