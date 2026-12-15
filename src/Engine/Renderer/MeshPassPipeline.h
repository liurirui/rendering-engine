#pragma once

#include "RenderItem.h"
#include <Assets/Material.h>
#include <RHI/RenderContext.h>

NAMESPACE_START

// 只在一段连续的网格绘制中使用。附件、深度偏置和混合方式由阶段确定，
// 每项只比较可能变化的状态。切换帧缓冲、视图或交还宿主后必须重新构造。
class MeshPassPipeline {
public:
    enum class Output { Surface, Shadow, Forward, ForwardWithOutline, Weighted };

    explicit MeshPassPipeline(Output output) : output_(output) {
        auto& raster = pipeline_.rasterizationState;
        auto& colors = raster.blendState.attachmentsBlendState;
        if (output == Output::Shadow) {
            // 斜率偏置由接收端按世界纹素计算。这里只保留深度量化补偿。
            raster.depthBiasConstant = 4.f;
            colors.push_back({});
        } else if (output != Output::Surface) {
            for (unsigned i = 0; i < 2; ++i) {
                PipelineColorBlendAttachment color;
                color.attachment = i;
                if (output == Output::Weighted)
                    color.blendState = {BlendFactor::One, BlendFactor::One, BlendFactor::One, BlendFactor::One};
                else color.blendState.srcColor = BlendFactor::SrcAlpha;
                colors.push_back(color);
            }
            if (output == Output::ForwardWithOutline) {
                colors.push_back({2, {}, false});
                colors.push_back({3, {}, false});
            }
        }
    }

    // 返回程序是否切换，供调用方刷新视图常量。逐物参数仍由每次绘制单独写入。
    bool bind(RenderContext& context, Shader& shader, const RenderItem& item, bool writeOutline = false) {
        const bool programChanged = pipeline_.shader != &shader;
        const auto cull = item.material->doubleSided ? CullMode::None : CullMode::Back;
        const auto front = glm::determinant(glm::mat3(item.worldMatrix)) < 0.f ? FrontFaceDir::CW : FrontFaceDir::CCW;
        auto& raster = pipeline_.rasterizationState;
        auto& colors = raster.blendState.attachmentsBlendState;
        bool changed = programChanged || raster.cullMode != cull || raster.frontFaceDir != front;
        if (output_ == Output::Forward || output_ == Output::ForwardWithOutline) {
            const bool blend = item.material->isTransparent();
            changed |= colors[0].blendState.enabled != blend;
            colors[0].blendState.enabled = colors[1].blendState.enabled = blend;
            if (output_ == Output::ForwardWithOutline) {
                changed |= colors[2].writeColor != writeOutline;
                colors[2].writeColor = colors[3].writeColor = writeOutline;
            }
        }
        if (changed) {
            pipeline_.shader = &shader;
            raster.cullMode = cull;
            raster.frontFaceDir = front;
            context.bindPipeline(pipeline_);
        }
        return programChanged;
    }

private:
    Output output_;
    GraphicsPipeline pipeline_;
};

NAMESPACE_END
