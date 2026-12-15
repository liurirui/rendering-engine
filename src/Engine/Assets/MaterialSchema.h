#pragma once

#include "Material.h"
#include <map>
#include <string_view>
#include <variant>
#include <vector>

NAMESPACE_START

using MaterialTexture = std::shared_ptr<Texture2D>;
using MaterialValue = std::variant<float, glm::vec3, bool, MaterialAlphaMode, MaterialWorkflow,
    ShadingModel, MaterialTexture, MaterialUV>;
using MaterialMember = std::variant<float Material::*, glm::vec3 Material::*, bool Material::*,
    MaterialAlphaMode Material::*, MaterialWorkflow Material::*, ShadingModel Material::*, MaterialTexture Material::*,
    MaterialUV Material::*>;

// 比较历史状态时，同一分量的两个 NaN 视为相同。新输入仍由 schema 严格校验。
bool sameMaterialValue(const MaterialValue& a, const MaterialValue& b);

enum class MaterialDomain { Data, LinearRGB, SRGB };
enum class TextureSemantic { None, BaseColor, Normal, Specular, Reflection, Metallic, Roughness,
    MetallicRoughness, Occlusion, Emissive, Height, ToonRamp, ToonFace };
// CustomOnly 保留旧数据供自定义技术读取，内置着色器没有对应的编辑入口。
enum class MaterialTechnique { Common, Lit, MetallicRoughness, SpecularGlossiness, CustomOnly, Toon };

struct MaterialParameter {
    // 持久化只使用稳定 ID。类型由成员指针决定，数值范围含端点，向量逐分量检查。
    std::string_view id;
    MaterialMember member;
    float minimum = 0.f;
    float maximum = 1.f;
    MaterialDomain domain = MaterialDomain::Data;
    TextureSemantic semantic = TextureSemantic::None;
    MaterialTechnique technique = MaterialTechnique::Common;

    bool appliesTo(const Material& material) const;
    MaterialValue read(const Material& material) const;
    MaterialValue defaultValue() const { return read(Material{}); }
    bool accepts(const MaterialValue& value) const;
    bool write(Material& material, const MaterialValue& value) const;
};

// 描述符和 ID 为静态只读数据，引用在进程内有效。
const std::vector<MaterialParameter>& materialSchema();
const MaterialParameter* materialParameter(std::string_view id);

// 从贴图成员找到对应坐标。自定义高度图没有内置采样通路。
MaterialUV Material::* materialUVSlot(MaterialTexture Material::* slot);

enum class LegacyMaterialMode { Differences, PreserveSnapshot };

class MaterialOverrides {
public:
    // 空贴图是显式值。只有 reset 恢复继承，设为与基础值相同也保留覆盖。
    bool set(std::string_view id, const MaterialValue& value);
    bool reset(std::string_view id) { return values_.erase(id) != 0; }
    const MaterialValue* find(std::string_view id) const;
    bool empty() const { return values_.empty(); }
    // 比较完整稀疏覆盖。显式空贴图和显式同值均区别于缺项，顺序仅用于进程内查找。
    bool operator<(const MaterialOverrides& other) const;
    Material resolve(const Material& base) const;
    // 只复制已有数据，用于撤销时保留旧值和缺项。新输入必须走 set 校验。
    void capture(std::string_view id, const Material& source);
    void copyFrom(std::string_view id, const MaterialOverrides& source);
    void applyTo(Material& target) const;

    static MaterialOverrides migrate(const Material& base, const Material& snapshot, LegacyMaterialMode mode);
private:
    // 键始终取自描述符，不能借用调用者传入的字符串。
    std::map<std::string_view, MaterialValue> values_;
};

// 场景网格拥有实例。重导只换基础引用，覆盖项随实例保留。
struct MaterialInstance {
    std::shared_ptr<MaterialAsset> baseMaterial;
    MaterialOverrides overrides;

    explicit MaterialInstance(std::shared_ptr<MaterialAsset> base = nullptr)
        : baseMaterial(std::move(base)) {}
};

// 直接提交可以只给实例。若同时指定资产，以该次提交的资产为准。
inline Material resolveMaterial(const MaterialAsset* asset, const MaterialInstance* instance) {
    if (!asset && instance) asset = instance->baseMaterial.get();
    if (!instance) return asset ? asset->material : Material{};
    return asset ? instance->overrides.resolve(asset->material) : instance->overrides.resolve(Material{});
}

NAMESPACE_END
