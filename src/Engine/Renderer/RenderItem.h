#pragma once

#include <Base/Bounds.h>
#include <Base/Constants.h>
#include <Assets/MeshRange.h>
#include <Assets/ShaderLibrary.h>
#include <glm/glm.hpp>
#include <cstdint>
#include <memory>
#include <optional>

NAMESPACE_START

class Material;
class Shader;
class MeshResource;
struct MaterialAsset;
struct MaterialInstance;
struct DeformationDraw;
struct MeshDeformationFrame;

// 队列项保存共享资源，以及从帧输入计算出的世界包围盒和排序信息。
struct RenderItem {
    std::shared_ptr<const MeshResource> meshResource;
    std::shared_ptr<const MaterialAsset> materialAsset;
    std::shared_ptr<const MaterialInstance> materialInstance;
    // 同一视图内共享一份有效材质快照，图中的多个阶段读取相同的数据与纹理引用。
    std::shared_ptr<const Material> material;
    // 队列项持有本视图解析的只读变体。可见项与阴影项共享选择，不引用构建器的临时字典。
    std::shared_ptr<const ShaderHandle> shaderSelection;
    const ShaderHandle& shader() const {
        // 仅为包围盒或测试手工构造的队列项可以没有着色器。
        static const ShaderHandle empty;
        return shaderSelection ? *shaderSelection : empty;
    }
    bool sameShader(const RenderItem& other) const {
        return shaderSelection == other.shaderSelection ||
            (shader().name == other.shader().name && shader().defines == other.shader().defines);
    }
    bool supportsNormalMapping = false;
    glm::mat4 worldMatrix = glm::mat4(1.0f);
    Bounds worldBounds;
    float cameraDistance = 0.0f;
    bool castShadows = true;
    bool receiveShadows = true;
    bool transparent = false;
    std::optional<glm::mat4> previousWorldMatrix;
    // 入队时已校验的非空索引范围，所有绘制阶段使用同一段。
    MeshRange range;
    std::uint64_t geometryRevision = 0;
    std::shared_ptr<const DeformationDraw> deformation;
    std::shared_ptr<const MeshDeformationFrame> deformationFrame;
    std::shared_ptr<Shader> deformationShadowShader;
    std::uint64_t deformationShadowRevision = 0;
};

NAMESPACE_END
