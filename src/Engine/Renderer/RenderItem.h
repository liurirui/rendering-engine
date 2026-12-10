#pragma once

#include <Base/Bounds.h>
#include <Base/Constants.h>
#include <glm/glm.hpp>
#include <memory>
#include <optional>

NAMESPACE_START

class Material;
class MeshResource;
struct MaterialAsset;
struct MaterialInstance;

// 队列项保存共享资源，以及从帧输入计算出的世界包围盒和排序信息。
struct RenderItem {
    std::shared_ptr<const MeshResource> meshResource;
    std::shared_ptr<const MaterialAsset> materialAsset;
    std::shared_ptr<const MaterialInstance> materialInstance;
    // 指向上述共享引用之一持有的材质，或静态默认材质。
    const Material* material = nullptr;
    bool supportsNormalMapping = false;
    glm::mat4 worldMatrix = glm::mat4(1.0f);
    Bounds worldBounds;
    float cameraDistance = 0.0f;
    bool castShadows = true;
    bool receiveShadows = true;
    bool transparent = false;
    std::optional<glm::mat4> previousWorldMatrix;
};

NAMESPACE_END
