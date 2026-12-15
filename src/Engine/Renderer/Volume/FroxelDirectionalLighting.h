#pragma once

#include <Renderer/RenderGraph/RenderGraphResource.h>
#include <Renderer/Shadow/DirectionalShadow.h>
#include <glm/glm.hpp>
#include <array>
#include <optional>

NAMESPACE_START

class DirectionLight;
struct FroxelDirectionalLightingOptions;

struct FroxelDirectionalInput {
    const DirectionLight* light = nullptr;
    RenderGraphResourceHandle depth;
    RenderGraphResourceHandle atlas;
    glm::mat4 clipFromWorld{1.f};
    const DirectionalShadowCascades* cascades = nullptr; // 仅在建立本帧参数时借用。
    // 仅整张图直接复用时允许读取导入内容。局部更新失败也要回退。
    bool reuseDepth = false;
    bool reuseAtlas = false;
};

struct alignas(16) FroxelDirectionalParameters {
    std::array<glm::mat4, maxDirectionalShadowCascades> clipFromWorld;
    glm::vec4 cascadeEnds{0.f}; // 相机正向视距，单位为米。
    glm::vec4 cascadeBlendStarts{0.f};
    glm::vec4 constantDepthBias{0.f}; // 单区与各级的归一化阴影深度偏置。
    glm::vec4 propagationAndAnisotropy{0.f}; // 光传播单位向量和 HG 的 g。
    glm::vec4 colorIntensity{0.f}; // 保留线性 RGB 与输入强度，避免在着雾前截断。
    glm::vec4 globalAlbedo{0.f};
    glm::uvec4 shadow{0}; // 投影数量、过滤半径、保留、保留。
};

struct FroxelDirectionalLighting {
    FroxelDirectionalParameters parameters;
    RenderGraphResourceHandle singleDepth;
    std::optional<FroxelDirectionalParameters> cascadeParameters;
    RenderGraphResourceHandle cascadeAtlas;
};

std::optional<FroxelDirectionalLighting> prepareFroxelDirectionalLighting(const FroxelDirectionalInput& input,
    const FroxelDirectionalLightingOptions& options);

NAMESPACE_END
