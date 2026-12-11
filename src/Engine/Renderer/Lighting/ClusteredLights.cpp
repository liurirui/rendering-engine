#include "ClusteredLights.h"

#include "LocalLights.h"
#include <Assets/ShaderLibrary.h>
#include <Base/Camera.h>
#include <Renderer/RenderGraph/RenderGraph.h>
#include <RHI/RenderContext.h>
#include <algorithm>
#include <cmath>
#include <limits>

NAMESPACE_START

namespace {

constexpr std::uint32_t workGroupWidth = 64;
constexpr std::array<std::uint32_t, 3> localSize{workGroupWidth, 1, 1};

struct alignas(16) ClusterParameters {
    glm::mat4 viewFromWorld;
    glm::vec4 projectionScaleOffset;
    glm::vec4 depthRange;
    glm::uvec4 viewportTileLightCount;
    glm::uvec4 dimensionsCapacity;
};

static_assert(sizeof(ClusterParameters) == 128 && sizeof(ClusterLightSpan) == 8 && sizeof(ClusterLightMetrics) == 16);

ClusterLightBuffer allocateBuffer(RenderContext& context, const char* name, std::size_t bytes,
    const void* contents = nullptr, BufferHostAccess hostAccess = BufferHostAccess::None) {
    return {context.createBuffer({bytes, BufferUsage::Storage, hostAccess, name}, contents), {}};
}

void importBuffer(RenderGraph& graph, ClusterLightBuffer& buffer, bool initialized = false) {
    const auto& name = buffer.native->desc().debugName;
    buffer.handle = initialized ? graph.importBuffer(name.c_str(), *buffer.native, buffer.range(), BufferAccess::Undefined) :
        graph.importBuffer(name.c_str(), *buffer.native);
}

struct ClusterLightBuildBuffers {
    ClusterLightBuffer parameters;
    ClusterLightBuffer counts;
};

} // 匿名命名空间结束

std::shared_ptr<ClusterLightGrid> addClusterLightPasses(RenderContext& context, ShaderLibrary& shaderLibrary,
    RenderGraph& graph, const LocalLights& localLights, const CameraView& view, glm::ivec2 sceneExtent,
    float nearDepth, float farDepth, std::uint32_t indexCapacity, bool readBackLists) {
    const auto capabilities = context.computeCapabilities();
    if (!capabilities || localLights.data.empty() || sceneExtent.x <= 0 || sceneExtent.y <= 0 ||
        !std::isfinite(nearDepth) || !std::isfinite(farDepth) || nearDepth <= 0.f || farDepth <= nearDepth ||
        !std::isfinite(view.projection[0].x) || !std::isfinite(view.projection[1].y) ||
        !(view.projection[0].x > 0.f) || !(view.projection[1].y > 0.f) ||
        !std::isfinite(view.projection[2].x) || !std::isfinite(view.projection[2].y) ||
        view.projection[2].w != -1.f || view.projection[3].w != 0.f) return {};

    const glm::uvec2 extent(sceneExtent);
    const glm::uvec2 tileCounts = (extent + (ClusterLightGrid::tileSize - 1)) / ClusterLightGrid::tileSize;
    const auto clusterCount = std::uint64_t(tileCounts.x) * tileCounts.y * ClusterLightGrid::depthSlices;
    const auto maxCount = (std::numeric_limits<std::uint32_t>::max)() - workGroupWidth;
    // 某些实现将空运行时数组的最小块尺寸反射为一个 vec4；实际容量仍由着色器参数限制。
    const auto indexCount = (std::max)(4u, indexCapacity);
    // 帧内总计数与着色器索引均使用 32 位无符号整数，上传前校验其上界和各缓冲的设备范围。
    if (clusterCount > maxCount / localLights.data.size() ||
        (clusterCount + workGroupWidth - 1) / workGroupWidth > capabilities->workGroups.maxGroupCount[0] ||
        clusterCount * sizeof(ClusterLightSpan) > capabilities->maxStorageBufferRange ||
        localLights.data.size() * sizeof(LocalLightData) > capabilities->maxStorageBufferRange ||
        std::uint64_t(indexCount) * sizeof(std::uint32_t) > capabilities->maxStorageBufferRange) return {};

    const auto pipelines = shaderLibrary.getComputePassesWithSharedSource({
        ShaderHandle(ShaderLibrary::ClusterLightCountShaderName(), {"ENGINE_CLUSTER_COUNT"}),
        ShaderHandle(ShaderLibrary::ClusterLightPrefixShaderName(), {"ENGINE_CLUSTER_PREFIX"}),
        ShaderHandle(ShaderLibrary::ClusterLightFillShaderName(), {"ENGINE_CLUSTER_FILL"})});
    if (pipelines.size() != 3) return {};
    const auto& count = pipelines[0];
    const auto& prefix = pipelines[1];
    const auto& fill = pipelines[2];
    if (count->layout().localSize != localSize ||
        prefix->layout().localSize != localSize || fill->layout().localSize != localSize) return {};

    const auto grid = std::make_shared<ClusterLightGrid>();
    grid->dimensions = glm::uvec3(tileCounts, ClusterLightGrid::depthSlices);
    grid->indexCapacity = indexCapacity;
    const ClusterParameters parameters{view.view,
        {view.projection[0].x, view.projection[1].y, view.projection[2].x, view.projection[2].y},
        {nearDepth, farDepth, static_cast<float>(std::log(double(farDepth) / nearDepth)), std::log(nearDepth)},
        {extent.x, extent.y, ClusterLightGrid::tileSize, static_cast<std::uint32_t>(localLights.data.size())},
        glm::uvec4(grid->dimensions, indexCapacity)};
    const auto build = std::make_shared<ClusterLightBuildBuffers>();
    build->parameters = allocateBuffer(context, "lighting/cluster-parameters", sizeof(parameters), &parameters);
    build->counts = allocateBuffer(context, "lighting/cluster-counts", static_cast<std::size_t>(clusterCount) * sizeof(std::uint32_t));
    grid->lights = allocateBuffer(context, "lighting/local-lights", localLights.data.size() * sizeof(LocalLightData), localLights.data.data());
    const auto listAccess = readBackLists ? BufferHostAccess::Readback : BufferHostAccess::None;
    grid->spans = allocateBuffer(context, "lighting/cluster-spans", static_cast<std::size_t>(clusterCount) * sizeof(ClusterLightSpan), nullptr, listAccess);
    grid->indices = allocateBuffer(context, "lighting/cluster-indices", static_cast<std::size_t>(indexCount) * sizeof(std::uint32_t), nullptr, listAccess);
    grid->metrics = allocateBuffer(context, "lighting/cluster-metrics", sizeof(ClusterLightMetrics), nullptr, BufferHostAccess::Readback);
    if (!build->parameters.native || !build->counts.native || !grid->lights.native || !grid->spans.native ||
        !grid->indices.native || !grid->metrics.native) return {};

    importBuffer(graph, build->parameters, true);
    importBuffer(graph, grid->lights, true);
    importBuffer(graph, build->counts);
    importBuffer(graph, grid->spans);
    importBuffer(graph, grid->indices);
    importBuffer(graph, grid->metrics);

    const auto groups = static_cast<std::uint32_t>((clusterCount + workGroupWidth - 1) / workGroupWidth);
    using Access = BufferAccess;
    using Result = RenderGraphPassResult;
    graph.addPass("cluster light count", {build->parameters.access(Access::StorageRead), grid->lights.access(Access::StorageRead),
        build->counts.access(Access::StorageWrite)}, [grid, build, count, groups](RenderContext* rhi, const RenderGraphPassInputs& inputs) {
        const std::vector<ComputeBufferBinding> bindings{build->parameters.binding(0, inputs), grid->lights.binding(1, inputs),
            build->counts.binding(2, inputs)};
        return rhi->dispatch(*count, bindings, {groups, 1, 1}) ? Result::Success : Result::Failed;
    });
    graph.addPass("cluster light prefix", {build->parameters.access(Access::StorageRead), build->counts.access(Access::StorageRead),
        grid->spans.access(Access::StorageWrite), grid->metrics.access(Access::StorageWrite)},
        [grid, build, prefix](RenderContext* rhi, const RenderGraphPassInputs& inputs) {
            const std::vector<ComputeBufferBinding> bindings{build->parameters.binding(0, inputs), build->counts.binding(1, inputs),
                grid->spans.binding(2, inputs), grid->metrics.binding(3, inputs)};
            return rhi->dispatch(*prefix, bindings, {1, 1, 1}) ? Result::Success : Result::Failed;
        });
    const auto fillPass = graph.addPass("cluster light fill", {build->parameters.access(Access::StorageRead), grid->lights.access(Access::StorageRead),
        grid->spans.access(Access::StorageRead), grid->indices.access(Access::StorageWrite)},
        [grid, build, fill, groups](RenderContext* rhi, const RenderGraphPassInputs& inputs) {
            const std::vector<ComputeBufferBinding> bindings{build->parameters.binding(0, inputs), grid->lights.binding(1, inputs),
                grid->spans.binding(2, inputs), grid->indices.binding(3, inputs)};
            return rhi->dispatch(*fill, bindings, {groups, 1, 1}) ? Result::Success : Result::Failed;
        });
    // Prefix 统计可写入的索引数，必须等本帧 Fill 成功，才能把该数值报告为已写入。
    auto completedIndices = grid->indices.access(readBackLists ? Access::HostRead : Access::StorageRead);
    completedIndices.producer = fillPass;
    std::vector<RenderGraphResourceAccess> readback{grid->metrics.access(Access::HostRead), completedIndices};
    if (readBackLists) {
        readback.push_back(grid->spans.access(Access::HostRead));
    }
    graph.addPass("cluster light metrics", std::move(readback), [grid](RenderContext*) {
        grid->metricsReady = true;
        return Result::Success;
    }, RenderGraphPassPurpose::SideEffect);
    return grid;
}

NAMESPACE_END
