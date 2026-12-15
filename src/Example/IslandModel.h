#pragma once

#include <Engine/Assets/AssetTypes.h>
#include <glm/glm.hpp>
#include <string>
#include <vector>

namespace realtimerenderingengine {
class AssetManager;
class Scene;
class SceneNode;

// 展示场景的程序化建模工具。坐标为局部米制，Y 向上、正面朝 +Z，外侧顶点逆时针。
// 一个模型可有多个材质段。相同模板的实例共享几何和材质，仍可逐个选择和改材质。
class IslandModel {
public:
    int paint(const char* name, glm::vec3 linearColor, float glow = 0.f);
    MaterialAsset& finish(int paint) { return *layers_.at(paint).material; }
    void tri(int paint, glm::vec3 a, glm::vec3 b, glm::vec3 c);
    void quad(int paint, glm::vec3 a, glm::vec3 b, glm::vec3 c, glm::vec3 d);
    void box(int paint, glm::vec3 center, glm::vec3 size, glm::mat3 rot = glm::mat3(1.f));
    void tower(int paint, glm::vec3 base, float r0, float r1, float height, int sides = 12);
    void beam(int paint, glm::vec3 a, glm::vec3 b, float width, float depth);

    // 仅隐藏贴近平面的次要构件。误差是相对于保留表面的局部距离。
    void detail(float error) { detailError_ = error; }
    void upload(AssetManager& assets, const std::string& key);
    SceneNode* place(Scene& scene, const std::string& name, glm::vec3 position,
        float yaw = 0.f, float scale = 1.f, bool casts = true, SceneNode* parent = nullptr) const;
private:
    struct Layer {
        std::shared_ptr<MaterialAsset> material;
        std::vector<unsigned> base, detail;
        float error = 0.f;
    };
    MeshAsset mesh_;
    std::vector<Layer> layers_;
    std::shared_ptr<const MeshAsset> asset_;
    float detailError_ = 0.f;
};

void buildIslandBasilica(IslandModel& m);
void buildIslandHouse(IslandModel& m, int style);
void buildIslandMill(IslandModel& m);
void buildIslandGatehouse(IslandModel& m);
void buildIslandLantern(IslandModel& m);

} // 命名空间 realtimerenderingengine
