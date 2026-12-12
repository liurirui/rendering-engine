#include "ProjectMaterials.h"
#include <charconv>
#include <iomanip>
#include <limits>
#include <locale>
#include <type_traits>
#include <sstream>
#include <stdexcept>

NAMESPACE_START

namespace {
void check(bool ok) {
    if (!ok) throw std::invalid_argument("Invalid project material section");
}

bool validId(const std::string& id) {
    return !id.empty() && id.size() <= 65536 && id.find_first_of("\n\r") == std::string::npos &&
        id.find(char(0)) == std::string::npos;
}

std::string quotedId(std::istream& in) {
    std::string id;
    in >> std::ws;
    check(in.peek() == '"' && (in >> std::quoted(id)) && validId(id));
    return id;
}

template<class T>
T number(std::istream& in) {
    std::string token;
    check(bool(in >> token));
    T value{};
    const auto end = token.data() + token.size();
    const auto result = std::from_chars(token.data(), end, value);
    check(result.ec == std::errc{} && result.ptr == end);
    return value;
}

template<class T>
T enumeration(std::istream& in, T last) {
    const auto value = number<unsigned>(in);
    check(value <= static_cast<unsigned>(last));
    return static_cast<T>(value);
}

void expect(std::istream& in, std::string_view expected) {
    std::string word;
    check((in >> word) && word == expected);
}

void writeImage(std::ostream& out, const AssetManager& assets, const MaterialParameter& field,
    const MaterialTexture& image) {
    if (!image) {
        out << "null";
        return;
    }
    auto origin = assets.textureSource(image);
    const auto& desc = image->desc();
    const bool srgb = field.domain == MaterialDomain::SRGB;
    check(origin && origin->digest && validId(origin->path) && (origin->embedded.empty() || validId(origin->embedded)) &&
        desc.format == (srgb ? TextureFormat::RGBA8_SRGB : TextureFormat::RGBA8_UNorm));
    const auto& sampler = desc.sampler;
    check(TextureVariant{*origin, srgb, sampler}.valid());
    const auto relative = std::filesystem::path(origin->path).lexically_relative(assets.resolvePath("."));
    const bool local = !relative.empty() && *relative.begin() != "..";
    out << (local ? "relative " : "external ") << std::quoted(local ? relative.generic_string() : origin->path)
        << ' ' << std::quoted(origin->embedded) << ' ' << *origin->digest << ' '
        << int(sampler.minFilter) << ' ' << int(sampler.magFilter) << ' ' << int(sampler.mipmapMode)
        << ' ' << int(sampler.addressMode) << ' ' << int(sampler.wrapV());
}

MaterialTexture readImage(std::istream& in, AssetManager& assets, const MaterialParameter& field) {
    std::string kind;
    check(bool(in >> kind));
    if (kind == "null") return {};
    TextureVariant variant;
    variant.srgb = field.domain == MaterialDomain::SRGB;
    auto& source = variant.source;
    source.path = quotedId(in);
    const std::filesystem::path path(source.path);
    if (kind == "relative") {
        check(!path.has_root_path() && path.lexically_normal() == path &&
            *path.begin() != ".." && source.path.find(':') == std::string::npos);
    } else check(kind == "external" && path.is_absolute());
    in >> std::ws;
    check(in.peek() == '"' && (in >> std::quoted(source.embedded)) &&
        (source.embedded.empty() || validId(source.embedded)));
    source.digest = number<std::uint64_t>(in);
    variant.sampler.minFilter = enumeration(in, TexelFilter::Linear);
    variant.sampler.magFilter = enumeration(in, TexelFilter::Linear);
    variant.sampler.mipmapMode = enumeration(in, MipmapMode::Linear);
    variant.sampler.addressMode = enumeration(in, SamplerAddressMode::ClampToEdge);
    variant.sampler.addressModeV = enumeration(in, SamplerAddressMode::ClampToEdge);
    auto image = assets.loadVariant(std::move(variant));
    check(bool(image));
    return image;
}

void writeValues(std::ostream& out, const AssetManager& assets, const MaterialOverrides& values) {
    for (const auto& field : materialSchema()) {
        const auto* value = values.find(field.id);
        if (!value) continue;
        check(field.accepts(*value));
        out << field.id << ' ';
        std::visit([&](const auto& v) {
            using T = std::decay_t<decltype(v)>;
            if constexpr (std::is_same_v<T, MaterialTexture>) writeImage(out, assets, field, v);
            else if constexpr (std::is_same_v<T, glm::vec3>) out << v.x << ' ' << v.y << ' ' << v.z;
            else if constexpr (std::is_same_v<T, MaterialUV>)
                out << v.set << ' ' << v.scale.x << ' ' << v.scale.y << ' ' << v.rotation << ' ' << v.offset.x << ' ' << v.offset.y;
            else if constexpr (std::is_enum_v<T>) out << static_cast<unsigned>(v);
            else out << v;
        }, *value);
        out << '\n';
    }
    out << "end\n";
}

MaterialOverrides readValues(std::istream& in, AssetManager& assets) {
    MaterialOverrides values;
    for (;;) {
        std::string id;
        check(bool(in >> id));
        if (id == "end") return values;
        const auto* field = materialParameter(id);
        check(field && !values.find(id));
        auto value = field->defaultValue();
        std::visit([&](auto& v) {
            using T = std::decay_t<decltype(v)>;
            if constexpr (std::is_same_v<T, MaterialTexture>) v = readImage(in, assets, *field);
            else if constexpr (std::is_same_v<T, glm::vec3>)
                v = {number<float>(in), number<float>(in), number<float>(in)};
            else if constexpr (std::is_same_v<T, MaterialUV>) {
                v.set = number<unsigned>(in);
                v.scale = {number<float>(in), number<float>(in)};
                v.rotation = number<float>(in);
                v.offset = {number<float>(in), number<float>(in)};
            } else if constexpr (std::is_same_v<T, bool>) v = enumeration(in, true);
            else if constexpr (std::is_same_v<T, MaterialAlphaMode>) v = enumeration(in, MaterialAlphaMode::Blend);
            else if constexpr (std::is_same_v<T, MaterialWorkflow>) v = enumeration(in, MaterialWorkflow::SpecularGlossiness);
            else if constexpr (std::is_same_v<T, ShadingModel>) v = enumeration(in, ShadingModel::Toon);
            else v = number<float>(in);
        }, value);
        check(values.set(field->id, value));
    }
}
}

bool ProjectMaterials::bind(Scene& scene, Mesh& mesh, std::string slotId, std::string assetId, const Material& base) {
    auto target = MaterialTarget::capture(scene, mesh, MaterialScope::Instance);
    if (!target || !validId(slotId) || !validId(assetId) || slots_.count(slotId)) return false;
    const auto asset = mesh.effectiveMaterialAsset();
    for (const auto& [key, binding] : slots_)
        if (binding.target.sameTarget(*target)) return false;
    for (const auto& [key, entry] : bases_)
        if ((entry.asset.lock() == asset) != (key == assetId)) return false;
    if (const auto found = bases_.find(assetId); found != bases_.end()) {
        for (const auto& field : materialSchema())
            if (!sameMaterialValue(field.read(found->second.value), field.read(base))) return false;
    } else bases_.emplace(assetId, Base{asset, base});
    slots_.emplace(std::move(slotId), Binding{std::move(*target), std::move(assetId)});
    return true;
}

bool ProjectMaterials::write(std::ostream& out, Scene& scene, const AssetManager& assets) const try {
    std::ostringstream buffer;
    buffer.imbue(std::locale::classic());
    buffer << std::setprecision(std::numeric_limits<float>::max_digits10);
    buffer << "materials 1 " << bases_.size() << ' ' << slots_.size() << '\n';
    for (const auto& [key, base] : bases_) {
        const auto asset = base.asset.lock();
        check(bool(asset));
        buffer << "asset " << std::quoted(key) << '\n';
        // 共享值相对导入或程序化初始值存差异；实例始终逐项保存真实覆盖，不能由有效值推断。
        MaterialOverrides changes;
        for (const auto& field : materialSchema())
            if (!sameMaterialValue(field.read(base.value), field.read(asset->material)))
                changes.capture(field.id, asset->material);
        writeValues(buffer, assets, changes);
    }
    for (const auto& [key, binding] : slots_) {
        const auto* mesh = binding.target.resolve(scene);
        check(mesh && mesh->effectiveMaterialAsset() == bases_.at(binding.assetId).asset.lock());
        buffer << "slot " << std::quoted(key) << ' ' << std::quoted(binding.assetId) << '\n';
        if (mesh->materialInstance) writeValues(buffer, assets, mesh->materialInstance->overrides);
        else buffer << "end\n";
    }
    check(bool(buffer));
    out << buffer.str();
    return bool(out);
} catch (const std::exception&) {
    return false;
}

bool ProjectMaterials::restore(std::istream& in, Scene& scene, AssetManager& assets, EditHistory& history) const {
    return read(in, scene, assets, &history);
}

bool ProjectMaterials::validate(std::istream& in, Scene& scene, AssetManager& assets) const {
    return read(in, scene, assets, nullptr);
}

bool ProjectMaterials::read(std::istream& in, Scene& scene, AssetManager& assets, EditHistory* history) const try {
    expect(in, "materials");
    check(number<unsigned>(in) == 1 && number<size_t>(in) == bases_.size() && number<size_t>(in) == slots_.size());
    std::map<std::string, Material> shared;
    std::map<std::string, std::shared_ptr<MaterialInstance>> local;
    for (size_t i = 0; i < bases_.size(); ++i) {
        expect(in, "asset");
        const auto key = quotedId(in);
        const auto& base = bases_.at(key);
        check(!shared.count(key));
        shared.emplace(key, readValues(in, assets).resolve(base.value));
    }
    for (size_t i = 0; i < slots_.size(); ++i) {
        expect(in, "slot");
        const auto key = quotedId(in);
        const auto& binding = slots_.at(key);
        check(!local.count(key) && quotedId(in) == binding.assetId);
        auto overrides = readValues(in, assets);
        auto& instance = local[key];
        if (!overrides.empty()) {
            instance = std::make_shared<MaterialInstance>(bases_.at(binding.assetId).asset.lock());
            instance->overrides = std::move(overrides);
        }
    }
    in >> std::ws;
    check(in.eof() && !in.bad());

    // 载图可能调用设备。完成所有读取后重新解析目标，发布阶段只交换已准备好的值和引用。
    struct Update {
        Mesh* mesh;
        std::shared_ptr<MaterialAsset> asset;
        std::shared_ptr<MaterialInstance> instance;
    };
    std::vector<Update> updates;
    for (const auto& [key, binding] : slots_) {
        auto* mesh = binding.target.resolve(scene);
        auto asset = bases_.at(binding.assetId).asset.lock();
        check(mesh && asset && mesh->effectiveMaterialAsset() == asset);
        updates.push_back({mesh, asset, local.at(key)});
    }
    if (!history) return true;
    static_assert(std::is_nothrow_swappable_v<Material>);
    for (auto& [key, material] : shared) {
        auto& current = bases_.at(key).asset.lock()->material;
        // 名称属于资产元数据，材质段只恢复参数表中的值。
        current.name.swap(material.name);
        std::swap(current, material);
    }
    for (auto& update : updates) {
        update.mesh->materialAsset = std::move(update.asset);
        update.mesh->materialInstance = std::move(update.instance);
    }
    history->clear();
    return true;
} catch (const std::exception&) {
    return false;
}

NAMESPACE_END
