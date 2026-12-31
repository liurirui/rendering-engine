#include <Scene/Scene.h>
#include <Renderer/SceneExtraction.h>
#include <Renderer/RenderFrameInput.h>
#include <iostream>
#include <stdexcept>

using namespace realtimerenderingengine;

namespace {
void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void verifyActiveSun() {
    Scene scene("sun selection");
    const glm::vec3 direction(0.f, -1.f, 0.f);
    auto& first = *scene.addDirectionalLight(direction, glm::vec3(1.f), 0.f).getLight();
    auto& second = *scene.addDirectionalLight(direction, glm::vec3(1.f), 5.f).getLight();
    const auto intensity = [&] {
        const auto frame = extractRenderFrameInput(scene);
        return frame.directionalLight ? frame.directionalLight->getIntensity() : -1.f;
    };
    require(intensity() == 5.f, "zero intensity sun masked an active sun");
    first.intensity = 2.f;
    require(intensity() == 2.f, "sun priority changed");
    first.enabled = false;
    require(intensity() == 5.f, "disabled sun masked an active sun");
    second.intensity = 0.f;
    require(!extractRenderFrameInput(scene).directionalLight, "inactive sun selected");
}

RenderFrameInput verifyHierarchy() {
    Scene scene("node lights");
    auto& lamp = scene.addSpotLight({1.f, 0.f, 0.f}, {1.f, 0.f, 0.f}, glm::vec3(1.f), 18.f);
    auto& spot = *lamp.getLight();
    spot.range = 7.f;
    spot.attenuationModel = LocalLightAttenuationModel::InverseSquare;
    spot.innerAngle = 12.f;
    spot.outerAngle = 24.f;
    scene.addDirectionalLight({0.f, -3.f, 0.f}, glm::vec3(1.f), 1.f);
    const auto initial = extractRenderFrameInput(scene);
    require(initial.spotLights.size() == 1 && initial.directionalLight && initial.lightLifetime &&
        initial.lightLifetime->size() == 2, "lost or duplicated node lights");
    auto parent = std::make_unique<SceneNode>("rig");
    auto* rig = parent.get();
    rig->getTransform().setLocalPosition({1.f, 2.f, 3.f});
    rig->getTransform().setLocalRotation({0.f, 0.f, 90.f});
    rig->getTransform().setLocalScale({-2.f, 3.f, .5f});
    require(scene.attach(std::move(parent)) && scene.reparent(&lamp, rig), "light parenting failed");
    const auto saved = extractRenderFrameInput(scene);
    const auto* light = saved.spotLights.at(0);
    // 变换顺序是 T·S·R，局部 +X 经旋转转为 +Y，再乘三并平移。
    require(saved.spotLights.size() == 1 && saved.pointLights.empty() && saved.directionalLight &&
        saved.directionalLight->getDirection() == glm::vec3(0.f, -1.f, 0.f) &&
        glm::length(light->getPosition() - glm::vec3(1.f, 5.f, 3.f)) < 1e-5f &&
        glm::length(light->getDirection() - glm::vec3(0.f, 1.f, 0.f)) < 1e-5f &&
        light->getRange() == 7.f && light->getIntensity() == 18.f && light->castShadows &&
        light->innerHalfAngle() == 12.f && light->outerHalfAngle() == 24.f &&
        light->attenuationModel() == LocalLightAttenuationModel::InverseSquare,
        "node transform or light properties did not survive extraction");
    rig->setVisible(false);
    require(extractRenderFrameInput(scene).spotLights.empty(), "hidden parent kept a light");
    rig->setVisible(true);
    auto data = *lamp.getLight();
    data.direction = {};
    lamp.setLight(data);
    require(extractRenderFrameInput(scene).spotLights.empty(), "invalid direction became a different beam");
    data.direction = {0.f, 0.f, -1.f};
    lamp.setLight(data);
    const auto id = lamp.getId();
    auto removed = scene.detach(&lamp);
    require(removed && !scene.findNode(id) && scene.attach(std::move(removed), rig) && scene.findNode(id) == &lamp,
        "detaching a light lost its stable identity");
    auto& point = scene.addPointLight({}, glm::vec3(1.f), 1.f);
    const auto mixed = extractRenderFrameInput(scene);
    point.getTransform().setLocalPosition({3.f, 1.f, 0.f});
    require(mixed.pointLights.at(0)->getPosition() == glm::vec3(0.f) &&
        mixed.spotLights.at(0)->getDirection().z == -1.f &&
        initial.spotLights.at(0)->getPosition() == glm::vec3(1.f, 0.f, 0.f) &&
        extractRenderFrameInput(scene).pointLights.at(0)->getPosition() == glm::vec3(3.f, 1.f, 0.f),
        "editing a node light changed an earlier snapshot");
    return saved;
}
}

int main() try {
    verifyActiveSun();
    const auto frame = verifyHierarchy();
    require(frame.spotLights.at(0)->getDirection().y > .999f && frame.directionalLight->getIntensity() == 1.f,
        "old frame did not retain its lights after scene destruction");
    std::cout << "Node lights, transform, visibility, detach and snapshot lifetime verified\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
