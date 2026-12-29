#pragma once
#include <Base/Constants.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <optional>

NAMESPACE_START
class Transform
{
public:
    Transform() = default;
    Transform(const Transform&) = default;
    Transform& operator=(const Transform& other) {
        local_ = other.local_;
        sampledLocal_ = other.sampledLocal_;
        dirty_ = true;
        return *this;
    }

    const glm::vec3& localPosition() const { return local_.position; }
    const glm::vec3& localRotation() const { return local_.rotation; }
    const glm::vec3& localScale() const { return local_.scale; }
    void setLocalPosition(const glm::vec3& value) { local_.position = value; dirty_ = true; }
    void setLocalRotation(const glm::vec3& degrees) { local_.rotation = degrees; dirty_ = true; }
    void setLocalScale(const glm::vec3& value) { local_.scale = value; dirty_ = true; }

    // 模型层级中定义的局部变换。在此基础上叠加运行时的平移、旋转和缩放，
    // 使模型实例在导入后仍可移动或缩放。
    void SetSourceLocalMatrix(const glm::mat4& matrix) { local_.source = matrix; dirty_ = true; }
    const glm::mat4& GetSourceLocalMatrix() const { return local_.source; }

    // 运行时编辑矩阵放在导入矩阵左侧，既能移动实例，又不会破坏模型层级变换。
    glm::mat4 getLocalMatrix() const {
        const auto& source = sampledLocal_ ? *sampledLocal_ : local_.source;
        // 导入骨骼通常没有额外编辑，直接使用当前局部姿态。
        if (local_.position == glm::vec3(0.f) && local_.rotation == glm::vec3(0.f) && local_.scale == glm::vec3(1.f))
            return source;
        return editMatrix() * source;
    }

    glm::mat4 editMatrix() const {
        glm::mat4 modelMatrix = glm::mat4(1.0f);
        modelMatrix = glm::translate(modelMatrix, local_.position);
        modelMatrix = glm::scale(modelMatrix, local_.scale);
        modelMatrix = glm::rotate(modelMatrix, glm::radians(local_.rotation.z), glm::vec3(0, 0, 1)); // 滚转
        modelMatrix = glm::rotate(modelMatrix, glm::radians(local_.rotation.y), glm::vec3(0, 1, 0)); // 偏航
        modelMatrix = glm::rotate(modelMatrix, glm::radians(local_.rotation.x), glm::vec3(1, 0, 0)); // 俯仰
        return modelMatrix;
    }

    const glm::mat4& worldMatrix() const { return world_; }

private:
    friend class Scene;
    struct LocalPose {
        glm::vec3 position{0.0f};
        glm::vec3 rotation{0.0f};
        glm::vec3 scale{1.0f};
        glm::mat4 source{1.0f};
    } local_;
    // 当前实例姿态覆盖导入局部矩阵。撤下姿态后仍使用原导入矩阵。
    void setSampledLocal(const glm::mat4* matrix) {
        const auto& current = sampledLocal_ ? *sampledLocal_ : local_.source;
        if (current != (matrix ? *matrix : local_.source)) dirty_ = true;
        if (matrix) sampledLocal_ = *matrix;
        else sampledLocal_.reset();
    }
    std::optional<glm::mat4> sampledLocal_;
    glm::mat4 world_{1.0f};
    bool dirty_ = true;
};
NAMESPACE_END
