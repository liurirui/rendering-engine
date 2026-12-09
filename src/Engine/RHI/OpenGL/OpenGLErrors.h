#pragma once

#include <Base/Logger.h>
#include <glad.h>
#include <string>

NAMESPACE_START

inline void reportPendingOpenGLErrors(const std::string& operation) {
    for (auto error = glGetError(); error != GL_NO_ERROR; error = glGetError()) {
        Logger::Warn("OpenGL error pending before " + operation + ": " + std::to_string(error));
    }
}

inline bool checkOpenGLErrors(const std::string& operation) {
    bool success = true;
    for (auto error = glGetError(); error != GL_NO_ERROR; error = glGetError()) {
        Logger::Error("OpenGL error during " + operation + ": " + std::to_string(error));
        success = false;
    }
    return success;
}

NAMESPACE_END
