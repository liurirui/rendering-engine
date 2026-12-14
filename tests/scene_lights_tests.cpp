#include <Scene/Scene.h>
#include <Scene/SceneRendering.h>
#include <Renderer/RenderFrameInput.h>
#include <iostream>
#include <stdexcept>

using namespace realtimerenderingengine;

namespace {
void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

RenderFrameInput verifyHierarchy() {
    Scene scene("node lights");
    auto* spot = static_cast<SpotLight*>(scene.AddLight(LightType::Spot, {1.f, 0.f, 0.f}, glm::vec3(1.f), 2.f));
    spot->setDirection({1.f, 0.f, 0.f});
    spot->setRange(7.f);
    spot->setIntensityCandela(18.f);
    spot->setCone(12.f, 24.f);
    auto* sun = scene.AddLight(LightType::Direction, {0.f, -3.f, 0.f}, glm::vec3(1.f), 1.f);
    const auto legacy = extractRenderFrameInput(scene);
    const auto nodes = scene.promoteLightsToNodes();
    require(nodes.size() == 2 && legacy.spotLights.at(0) == spot && legacy.directionalLight == sun &&
        scene.GetAllLights().empty() && !scene.GetMainDirectionalLight(), "legacy lights lost lifetime or were duplicated");
    auto parent = std::make_unique<SceneNode>("rig");
    auto* rig = parent.get();
    rig->getTransform().setLocalPosition({1.f, 2.f, 3.f});
    rig->getTransform().setLocalRotation({0.f, 0.f, 90.f});
    rig->getTransform().setLocalScale({-2.f, 3.f, .5f});
    require(scene.attach(std::move(parent)) && scene.reparent(nodes[0], rig), "light parenting failed");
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
    auto data = *nodes[0]->getLight();
    data.direction = {};
    nodes[0]->setLight(data);
    require(extractRenderFrameInput(scene).spotLights.empty(), "invalid direction became a different beam");
    data.direction = {0.f, 0.f, -1.f};
    nodes[0]->setLight(data);
    const auto id = nodes[0]->getId();
    auto removed = scene.detach(nodes[0]);
    require(removed && !scene.findNode(id) && scene.attach(std::move(removed), rig) && scene.findNode(id) == nodes[0],
        "detaching a light lost its stable identity");
    auto* point = scene.AddLight(LightType::Point, {}, glm::vec3(1.f), 1.f);
    const auto mixed = extractRenderFrameInput(scene);
    require(mixed.pointLights.at(0) == point && mixed.spotLights.at(0)->getDirection().z == -1.f &&
        spot->getPosition() == glm::vec3(1.f, 0.f, 0.f), "mixed lights changed the legacy snapshot");
    return saved;
}
}

int main() try {
    const auto frame = verifyHierarchy();
    require(frame.spotLights.at(0)->getDirection().y > .999f && frame.directionalLight->getIntensity() == 1.f,
        "old frame did not retain its lights after scene destruction");
    std::cout << "Node and legacy lights, transform, visibility, detach and snapshot lifetime verified\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
