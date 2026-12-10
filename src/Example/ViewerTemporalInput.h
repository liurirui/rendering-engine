#pragma once

#include "ViewerScene.h"
#include <Engine/Base/Camera.h>
#include <glfw3.h>

namespace realtimerenderingengine {

struct ViewerTemporalKeys {
    bool pause = false;
    bool step = false;
    bool rewind = false;
    bool cut = false;
};

class ViewerTemporalInput {
public:
    bool update(GLFWwindow* window, ViewerTemporalDemo& demo, Scene& scene, Camera& camera, bool acceptKeys) {
        const auto down = [&](int key) { return glfwGetKey(window, key) == GLFW_PRESS; };
        return update({down(GLFW_KEY_F6), down(GLFW_KEY_F7), down(GLFW_KEY_HOME), down(GLFW_KEY_F8)},
            demo, scene, camera, acceptKeys);
    }

    bool update(ViewerTemporalKeys keys, ViewerTemporalDemo& demo, Scene& scene, Camera& camera, bool acceptKeys) {
        const bool toggle = acceptKeys && keys.pause && !previous_.pause;
        const bool step = acceptKeys && keys.step && !previous_.step;
        const bool rewind = acceptKeys && keys.rewind && !previous_.rewind;
        const bool changed = acceptKeys && keys.cut && !previous_.cut;
        previous_ = keys;
        const bool reset = demo.update(scene, toggle, step, rewind);
        if (changed) {
            alternateCamera_ = !alternateCamera_;
            camera.setPosition({alternateCamera_ ? .35f : 0.f, 0.f, 3.f});
        }
        return reset || changed;
    }
private:
    ViewerTemporalKeys previous_;
    bool alternateCamera_ = false;
};

}
