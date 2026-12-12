#pragma once

#include <Renderer/RenderGraph/RenderGraphResource.h>
#include <Base/Camera.h>
#include <RHI/RenderContext.h>
#include <array>
#include <memory>

class RenderGraph;

NAMESPACE_START

struct FroxelTemporalPrograms;
enum class FroxelTemporalStatus;

struct FroxelTemporalGrid {
    glm::uvec3 extent{0};
    glm::uvec2 raster{0};
    std::uint32_t tileSize = 0;
    float maxDistance = 0.f;

    bool operator==(const FroxelTemporalGrid& other) const {
        return extent == other.extent && raster == other.raster && tileSize == other.tileSize && maxDistance == other.maxDistance;
    }
};

struct FroxelTemporalOutput {
    RenderGraphResourceHandle medium;
    FroxelTemporalStatus status;
};

// 每个 Renderer 的视图历史槽独立拥有两份未积分介质。帧图仅借用本帧读取和写入的一对纹理。
class FroxelTemporalHistory {
public:
    void beginFrame(bool continues, std::uint64_t budget);
    bool prepare(RenderContext& context, const FroxelTemporalGrid& grid, std::uint64_t pairBytes, std::uint64_t budget,
        const FroxelTemporalPrograms& programs);
    glm::vec3 sampleOffset() const;
    FroxelTemporalOutput schedule(RenderGraph& graph, RenderContext& context, const FroxelTemporalPrograms& programs,
        RenderGraphResourceHandle medium, RenderGraphResourceHandle gridParameters, BufferRange gridRange,
        const CameraView& view, float feedback);
    void finishFrame(bool used);

private:
    std::array<std::unique_ptr<Texture2D>, 2> images_;
    std::unique_ptr<Buffer> parameters_;
    std::weak_ptr<const ComputePipeline> historyProgram_;
    FroxelTemporalGrid grid_;
    CameraView previousView_;
    CameraView candidateView_;
    std::uint64_t imageBytes_ = 0;
    std::size_t previousSlot_ = 0;
    std::size_t sampleIndex_ = 0;
    bool valid_ = false;
    bool candidateWritten_ = false;
};

NAMESPACE_END
