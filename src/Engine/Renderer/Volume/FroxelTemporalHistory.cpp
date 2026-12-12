#include "FroxelTemporalHistory.h"

#include <Assets/ShaderLibrary.h>
#include <Renderer/RenderFrameOptions.h>
#include <Renderer/RenderGraph/RenderGraph.h>

NAMESPACE_START

namespace {

struct alignas(16) FogTemporalParameters {
    glm::mat4 previousClipFromWorld;
    glm::mat4 previousInverseProjection;
    glm::vec4 previousEyeAndFeedback; // 世界空间相机位置及 [0,1] 基础历史权重。
};

static_assert(sizeof(FogTemporalParameters) == 144 && offsetof(FogTemporalParameters, previousInverseProjection) == 64 &&
    offsetof(FogTemporalParameters, previousEyeAndFeedback) == 128);
constexpr BufferRange temporalRange{0, sizeof(FogTemporalParameters)};
constexpr TextureSubresourceRange volumeLevel{0, 1, 0, 1};

const std::array subcellSampleOffsets{
    glm::vec3(0.f, -.14f, .15f), glm::vec3(-.22f, .15f, -.15f), glm::vec3(.22f, -.32f, .05f),
    glm::vec3(-.34f, -.04f, .23f), glm::vec3(.34f, .25f, -.20f), glm::vec3(-.11f, -.22f, -.06f),
    glm::vec3(.11f, .04f, .10f), glm::vec3(-.04f, .32f, -.12f)
};

} // 匿名命名空间结束

void FroxelTemporalHistory::beginFrame(bool continues, std::uint64_t budget) {
    candidateWritten_ = false;
    if (imageBytes_ > budget / 2) {
        images_ = {};
        parameters_.reset();
        imageBytes_ = 0;
        continues = false;
    }
    if (!continues) {
        valid_ = false;
        sampleIndex_ = 0;
    }
}

bool FroxelTemporalHistory::prepare(RenderContext& context, const FroxelTemporalGrid& grid, std::uint64_t pairBytes, std::uint64_t budget,
    const FroxelTemporalPrograms& programs) {
    if (pairBytes > budget) {
        images_ = {};
        imageBytes_ = 0;
        valid_ = false;
        return false;
    }
    // 同一展开源码的积分与历史程序一起取得。重载换代时旧源项需要重新采集。
    if (historyProgram_.lock() != programs.reproject) {
        historyProgram_ = programs.reproject;
        valid_ = false;
        sampleIndex_ = 0;
    }
    if (images_[0] && grid == grid_) return true;
    images_ = {};
    imageBytes_ = 0;
    valid_ = false;
    sampleIndex_ = 0;
    TextureDesc desc;
    desc.kind = TextureKind::ThreeD;
    desc.width = grid.extent.x;
    desc.height = grid.extent.y;
    desc.depth = grid.extent.z;
    desc.format = TextureFormat::RGBA16_Float;
    desc.usage = TextureUsage::Storage;
    desc.sampler.minFilter = desc.sampler.magFilter = TexelFilter::Nearest;
    desc.sampler.addressMode = SamplerAddressMode::ClampToEdge;
    desc.debugName = "fog/history-0";
    auto first = context.createTexture(desc);
    if (!first) return false;
    desc.debugName = "fog/history-1";
    auto second = context.createTexture(desc);
    if (!second) return false;
    images_ = {std::move(first), std::move(second)};
    grid_ = grid;
    imageBytes_ = pairBytes;
    return true;
}

glm::vec3 FroxelTemporalHistory::sampleOffset() const {
    return subcellSampleOffsets[sampleIndex_];
}

FroxelTemporalOutput FroxelTemporalHistory::schedule(RenderGraph& graph, RenderContext& context, const FroxelTemporalPrograms& programs,
    RenderGraphResourceHandle medium, RenderGraphResourceHandle gridParameters, BufferRange gridRange, const CameraView& view,
    float feedback) {
    using Access = TextureAccess;
    const auto next = graph.importTexture("next fog history", *images_[previousSlot_ ^ 1]);
    auto pipeline = programs.seed;
    std::vector<RenderGraphResourceAccess> uses{{medium, Access::StorageRead, volumeLevel}, {next, Access::StorageWrite, volumeLevel}};
    RenderGraphResourceHandle previous, transform;
    if (valid_ && programs.reproject) {
        const FogTemporalParameters data{previousView_.viewProjection(), glm::inverse(previousView_.projection),
            {previousView_.position, feedback}};
        parameters_ = context.createBuffer({temporalRange.byteSize, BufferUsage::Storage, BufferHostAccess::None,
            "fog/history-parameters"}, &data);
        if (parameters_) {
            pipeline = programs.reproject;
            previous = graph.importTexture("previous fog history", *images_[previousSlot_], true);
            transform = graph.importBuffer("fog history parameters", *parameters_, temporalRange, BufferAccess::Undefined);
            uses.emplace_back(previous, Access::StorageRead, volumeLevel);
            uses.emplace_back(gridParameters, BufferAccess::StorageRead, gridRange);
            uses.emplace_back(transform, BufferAccess::StorageRead, temporalRange);
        }
    }
    const auto local = pipeline->layout().localSize;
    const auto extent = grid_.extent;
    const std::array groups{1u + (extent.x - 1) / local[0], 1u + (extent.y - 1) / local[1], 1u + (extent.z - 1) / local[2]};
    graph.addPass(previous.isValid() ? "reproject fog history" : "seed fog history", std::move(uses),
        [this, medium, next, previous, transform, gridParameters, gridRange, pipeline, groups, view](
            RenderContext* rhi, const RenderGraphPassInputs& inputs) {
            std::vector<ComputeBufferBinding> buffers;
            std::vector<ComputeImageBinding> images{{1, inputs.storageImage(medium), {}}, {2, inputs.storageImage(next), {}}};
            if (previous.isValid()) {
                buffers.push_back({0, inputs.buffer(gridParameters, gridRange), gridRange});
                buffers.push_back({4, inputs.buffer(transform, temporalRange), temporalRange});
                images.push_back({3, inputs.storageImage(previous), {}});
            }
            if (!rhi->dispatch(*pipeline, buffers, groups, images)) return RenderGraphPassResult::Failed;
            candidateWritten_ = true;
            candidateView_ = view;
            return RenderGraphPassResult::Success;
        });
    return {next, previous.isValid() ? FroxelTemporalStatus::Reprojected : FroxelTemporalStatus::Seeded};
}

void FroxelTemporalHistory::finishFrame(bool used) {
    valid_ = used && candidateWritten_;
    if (!valid_) {
        sampleIndex_ = 0;
        return;
    }
    previousView_ = candidateView_;
    previousSlot_ ^= 1;
    sampleIndex_ = (sampleIndex_ + 1) % subcellSampleOffsets.size();
}

NAMESPACE_END
