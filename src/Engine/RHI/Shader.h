#pragma once

#include <Base/Constants.h>
#include <glm/glm.hpp>
#include <cstdint>

NAMESPACE_START

struct ShaderProgramLayout;

struct ShaderFrameParameters {
    glm::mat4 projection{1.0f};
    glm::mat4 view{1.0f};
    glm::mat4 lightSpace{1.0f};
    glm::vec3 cameraPosition{0.0f};
};

struct ShaderObjectParameters {
    glm::mat4 model{1.0f};
    bool receiveShadows = false;
};

class Shader {
public:
    virtual ~Shader() = default;
    Shader(const Shader&) = delete;
    Shader& operator=(const Shader&) = delete;

    // 编译成功后替换可执行程序，失败时保留之前的程序。
    virtual bool compileAndReplace(const char* vertex, const char* fragment, const char* geometry = nullptr) = 0;
    virtual bool isValid() const = 0;
    // 在同一个 Shader 对象上，成功发布新的可执行程序后递增。零表示没有发布记录。
    std::uint64_t programRevision() const { return programRevision_; }
    // 返回当前已链接程序的反射视图。成功替换或销毁程序后需重新获取。
    virtual const ShaderProgramLayout* programLayout() const { return nullptr; }

    virtual void use() const = 0;
    virtual void setInt(const char* name, int value) const = 0;
    virtual void setFloat(const char* name, float value) const = 0;
    virtual void setVec2(const char* name, const glm::vec2& value) const = 0;
    virtual void setVec3(const char* name, const glm::vec3& value) const = 0;
    virtual void setMat4(const char* name, const glm::mat4& value) const = 0;

    // 从当前绑定程序的矩阵数组首元素开始写入。后端不支持或布局不匹配时返回 false。
    virtual bool setMat4Array(const char*, const glm::mat4*, std::uint32_t) const { return false; }

    void setBool(const char* name, bool value) const { setInt(name, value ? 1 : 0); }
    void setVec2(const char* name, float x, float y) const { setVec2(name, glm::vec2(x, y)); }
    void setVec3(const char* name, float x, float y, float z) const { setVec3(name, glm::vec3(x, y, z)); }
    void bindFrameParameters(const ShaderFrameParameters& frame) const {
        setMat4("projection", frame.projection);
        setMat4("view", frame.view);
        setMat4("lightSpaceMatrix", frame.lightSpace);
        setVec3("viewPos", frame.cameraPosition);
    }
    void bindObjectParameters(const ShaderObjectParameters& object) const {
        setMat4("model", object.model);
        setBool("receiveShadows", object.receiveShadows);
    }

protected:
    Shader() = default;
    void markProgramPublished() { ++programRevision_; }

private:
    std::uint64_t programRevision_ = 0;
};

NAMESPACE_END
