#pragma once

#include "ViewerTemporalInput.h"
#include <glfw3.h>

namespace realtimerenderingengine {

inline ViewerTemporalKeys readViewerTemporalKeys(GLFWwindow* window) {
    const auto down = [window](int key) { return glfwGetKey(window, key) == GLFW_PRESS; };
    return {down(GLFW_KEY_F6), down(GLFW_KEY_F7), down(GLFW_KEY_HOME), down(GLFW_KEY_F8)};
}

}
