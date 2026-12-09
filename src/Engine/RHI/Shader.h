#pragma once

#include <Base/Constants.h>
#include <glm/glm.hpp>

NAMESPACE_START

class Shader {
public:
    virtual ~Shader() = default;
    Shader(const Shader&) = delete;
    Shader& operator=(const Shader&) = delete;

    // Successful compilation replaces the executable program. Failure preserves any previous program.
    virtual bool compileAndReplace(const char* vertex, const char* fragment, const char* geometry = nullptr) = 0;
    virtual bool isValid() const = 0;

    virtual void use() const = 0;
    virtual void setInt(const char* name, int value) const = 0;
    virtual void setFloat(const char* name, float value) const = 0;
    virtual void setVec2(const char* name, const glm::vec2& value) const = 0;
    virtual void setVec3(const char* name, const glm::vec3& value) const = 0;
    virtual void setMat4(const char* name, const glm::mat4& value) const = 0;

    void setBool(const char* name, bool value) const { setInt(name, value ? 1 : 0); }
    void setVec2(const char* name, float x, float y) const { setVec2(name, glm::vec2(x, y)); }
    void setVec3(const char* name, float x, float y, float z) const { setVec3(name, glm::vec3(x, y, z)); }

protected:
    Shader() = default;
};

NAMESPACE_END
