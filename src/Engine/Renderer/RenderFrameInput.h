#pragma once

#include <Base/Bounds.h>
#include <Base/Constants.h>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

NAMESPACE_START

class DirectionLight;
class MeshResource;
class PointLight;
struct MaterialAsset;
struct MaterialInstance;

struct RenderInstance {
    std::shared_ptr<const MeshResource> meshResource;
    std::shared_ptr<const MaterialAsset> materialAsset;
    std::shared_ptr<const MaterialInstance> materialInstance;
    glm::mat4 worldMatrix{1.0f};
    Bounds localBounds;
    bool supportsNormalMapping = false;
    bool castShadows = true;
    bool receiveShadows = true;
};

struct RenderFrameInput {
    // Submit visible instances. GPU resources must belong to the renderer's context.
    std::vector<RenderInstance> instances;
    // Lights are borrowed for the duration of renderFrame().
    const DirectionLight* directionalLight = nullptr;
    std::vector<const PointLight*> pointLights;
    std::string environmentHdrPath;
    // Use a stable nonzero key across consecutive frames of the same world.
    // Zero starts fresh temporal history on every call.
    std::uint64_t historyKey = 0;
};

NAMESPACE_END
