#pragma once

#include <array>
#include <memory>
#include <glm/vec3.hpp>

namespace realtimerenderingengine {

class Scene;
class SceneNode;
class AssetManager;
struct MeshAsset;

enum class OutdoorPlant { Deciduous, Pine, Grass };

class OutdoorFoliage {
public:
    // 每个资产管理器使用一个生成器。根部在局部原点，默认高度依次为 4.6、5.6、0.45 米。
    // position 为世界坐标，scale 为正的统一倍率，yawRadians 绕 Y 轴。返回值由场景持有。
    SceneNode* add(Scene& scene, AssetManager& assets, OutdoorPlant plant, const glm::vec3& position,
        float scale = 1.f, float yawRadians = 0.f);

private:
    // 资产管理器和场景持有几何。弱引用只用于免去重复生成 CPU 网格。
    std::array<std::weak_ptr<const MeshAsset>, 3> meshes_;
};

} // 命名空间 realtimerenderingengine
