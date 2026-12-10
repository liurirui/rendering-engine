#pragma once
#include <Base/Constants.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

NAMESPACE_START
class Transform
{
public:
    Transform() = default;
    Transform(const Transform&) = default;
    Transform& operator=(const Transform& other) {
        local_ = other.local_;
        dirty_ = true;
        return *this;
    }

    const glm::vec3& localPosition() const { return local_.position; }
    const glm::vec3& localRotation() const { return local_.rotation; }
    const glm::vec3& localScale() const { return local_.scale; }
    void setLocalPosition(const glm::vec3& value) { local_.position = value; dirty_ = true; }
    void setLocalRotation(const glm::vec3& degrees) { local_.rotation = degrees; dirty_ = true; }
    void setLocalScale(const glm::vec3& value) { local_.scale = value; dirty_ = true; }

    // Authored local transform imported from the model hierarchy. Runtime TRS
    // is composed on top so the model instance can still be moved or scaled.
    void SetSourceLocalMatrix(const glm::mat4& matrix) { local_.source = matrix; dirty_ = true; }
    const glm::mat4& GetSourceLocalMatrix() const { return local_.source; }

    // 运行时编辑矩阵放在导入矩阵左侧，既能移动实例，又不会破坏模型层级变换。
    glm::mat4 getLocalMatrix() const {
        glm::mat4 modelMatrix = glm::mat4(1.0f);
        modelMatrix = glm::translate(modelMatrix, local_.position);
        modelMatrix = glm::scale(modelMatrix, local_.scale);
        modelMatrix = glm::rotate(modelMatrix, glm::radians(local_.rotation.z), glm::vec3(0, 0, 1)); // Roll
        modelMatrix = glm::rotate(modelMatrix, glm::radians(local_.rotation.y), glm::vec3(0, 1, 0)); // Yaw
        modelMatrix = glm::rotate(modelMatrix, glm::radians(local_.rotation.x), glm::vec3(1, 0, 0)); // Pitch
        return modelMatrix * local_.source;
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
    glm::mat4 world_{1.0f};
    bool dirty_ = true;
};
NAMESPACE_END
