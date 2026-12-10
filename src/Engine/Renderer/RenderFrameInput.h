#pragma once

#include <Base/Bounds.h>
#include <Base/Constants.h>
#include <Base/Light.h>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

NAMESPACE_START

class MeshResource;
struct MaterialAsset;
struct MaterialInstance;

// Scoped to the input's world. A host may use its own stable object and submesh identifiers.
struct InstanceKey {
    std::uint64_t node = 0;
    std::uint64_t submesh = 0;

    bool operator==(const InstanceKey& other) const {
        return node == other.node && submesh == other.submesh;
    }
    bool operator<(const InstanceKey& other) const {
        return std::tie(node, submesh) < std::tie(other.node, other.submesh);
    }
};

struct RenderInstance {
    std::shared_ptr<const MeshResource> meshResource;
    std::shared_ptr<const MaterialAsset> materialAsset;
    std::shared_ptr<const MaterialInstance> materialInstance;
    glm::mat4 worldMatrix{1.0f};
    Bounds localBounds;
    bool supportsNormalMapping = false;
    bool castShadows = true;
    bool receiveShadows = true;
    std::optional<InstanceKey> key;
    std::optional<glm::mat4> previousWorldMatrix;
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
