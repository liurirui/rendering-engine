#pragma once

#include <Base/Constants.h>
#include <Renderer/RenderFrameOptions.h>
#include <Renderer/RenderGraph/RenderGraphPass.h>
#include <RHI/ComputePipeline.h>
#include <glm/glm.hpp>
#include <memory>
#include <string>

class RenderGraph;

NAMESPACE_START

class RenderContext;
struct ClusterLightBuildPrograms;
struct FrameSubmission;
struct CameraView;
struct LocalLights;

struct ClusterLightSpan {
    std::uint32_t offset = 0;
    std::uint32_t count = 0;
};

struct ClusterLightBuffer {
    std::unique_ptr<Buffer> native;
    RenderGraphResourceHandle handle;

    BufferRange range() const { return {0, native->desc().byteSize}; }
    RenderGraphResourceAccess access(BufferAccess usage) const { return {handle, usage, range()}; }
    ComputeBufferBinding binding(std::uint32_t slot, const RenderGraphPassInputs& inputs) const {
        return {slot, inputs.buffer(handle, range()), range()};
    }
};

struct ClusterLightGrid {
    static constexpr std::uint32_t tileSize = 32;
    static constexpr std::uint32_t depthSlices = 24;

    glm::uvec3 dimensions{0};
    std::uint32_t indexCapacity = 0;
    std::string addressContract; // 本帧 GPU 构建实际使用的簇坐标程序快照。
    ClusterLightBuffer parameters;
    ClusterLightBuffer lights;
    ClusterLightBuffer spans;
    // 只有前 writtenIndices 个元素有效，任何消费者都通过簇的 span 读取。
    ClusterLightBuffer indices;
    ClusterLightBuffer metrics;
    bool metricsReady = false; // 图中的 HostRead 转换成功后，提交该批次即可读回。
    std::shared_ptr<const FrameSubmission> metricsSubmission;
};

enum class ClusterReadback { None, Metrics, Lists };

// 按当前帧实际视口与透视投影构建覆盖 nearDepth 到 farDepth 的整段视空间光表。
// 导出的 GPU 区间由返回对象和已登记的阶段共用，随图资源生命周期释放。
std::shared_ptr<ClusterLightGrid> addClusterLightPasses(RenderContext& context, const ClusterLightBuildPrograms& programs,
    RenderGraph& graph, const LocalLights& localLights, const CameraView& view, glm::ivec2 sceneExtent,
    float nearDepth, float farDepth, std::uint32_t indexCapacity, ClusterReadback readback);

NAMESPACE_END
