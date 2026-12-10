#pragma once

#include <Base/Bounds.h>
#include <Base/Constants.h>
#include <Base/Light.h>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

NAMESPACE_START

class MeshResource;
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
    // Direct hosts keep these lights alive during renderFrame(); scene extraction retains their owner below.
    const DirectionLight* directionalLight = nullptr;
    std::vector<const PointLight*> pointLights;
    std::string environmentHdrPath;
    // Use a stable nonzero key across consecutive frames of the same world.
    // Zero starts fresh temporal history on every call.
    std::uint64_t historyKey = 0;
    // Keeps extracted light objects alive without freezing their properties.
    std::shared_ptr<const LightCollection> lightLifetime;
};

NAMESPACE_END
