#include "ProjectMaterials.h"
#include "ProjectText.h"
#include <iomanip>
#include <limits>
#include <locale>
#include <type_traits>
#include <sstream>
#include <stdexcept>

NAMESPACE_START

namespace {
using project_text::check;
using project_text::expect;
using project_text::number;
using project_text::quotedId;
using project_text::validId;

template<class T>
T enumeration(std::istream& in, T last) {
    const auto value = number<unsigned>(in);
    check(value <= static_cast<unsigned>(last));
    return static_cast<T>(value);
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

struct MissingImage {
    std::string uri;
};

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
    check(variant.valid());
    std::error_code error;
    if (std::filesystem::status(assets.resolvePath(source.path), error).type() == std::filesystem::file_type::not_found)
        throw MissingImage{source.path};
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
    auto target = MeshTarget::capture(scene, mesh);
    return target && bind(std::move(*target), mesh, std::move(slotId), std::move(assetId), base);
}

bool ProjectMaterials::bind(MeshTarget target, const Mesh& mesh, std::string slotId, std::string assetId,
    const Material& base) {
    if (!target.nodeId() || !validId(slotId) || !validId(assetId) || slots_.count(slotId)) return false;
    const auto asset = mesh.originalMaterialAsset();
    if (!asset) return false;
    const auto slot = std::make_pair(target.nodeId(), mesh.slotId());
    if (registeredSlots_.count(slot)) {
        for (const auto& [key, binding] : slots_)
            if (binding.target.sameTarget(target)) return false;
    }
    if (const auto found = bases_.find(assetId); found != bases_.end()) {
        if (found->second.asset.lock() != asset) return false;
        for (const auto& field : materialSchema())
            if (!sameMaterialValue(field.read(found->second.value), field.read(base))) return false;
    } else {
        // 旧资产释放后地址可能被复用。只有仍在使用的同一资产才不能登记第二个文档键。
        if (registeredAssets_.count(asset.get())) {
            for (const auto& [key, entry] : bases_)
                if (entry.asset.lock() == asset) return false;
        }
        registeredAssets_.insert(asset.get());
        bases_.emplace(assetId, Base{asset, base});
    }
    registeredSlots_.insert(slot);
    slots_.emplace(std::move(slotId), Binding{std::move(target), std::move(assetId)});
    return true;
}

bool ProjectMaterials::write(std::ostream& out, Scene& scene, const AssetManager& assets) const {
    return write(out, scene, assets, Format::Original);
}

bool ProjectMaterials::write(std::ostream& out, Scene& scene, const AssetManager& assets, Format format) const try {
    std::ostringstream buffer;
    buffer.imbue(std::locale::classic());
    buffer << std::setprecision(std::numeric_limits<float>::max_digits10);
    std::map<const MaterialAsset*, std::string> ids;
    buffer << (format == Format::WithBindings ? "materials 2 " : "materials 1 ") << bases_.size() << ' ' << slots_.size() << '\n';
    for (const auto& [key, base] : bases_) {
        const auto asset = base.asset.lock();
        check(asset && ids.emplace(asset.get(), key).second);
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
        check(mesh && mesh->originalMaterialAsset() == bases_.at(binding.assetId).asset.lock());
        buffer << "slot " << std::quoted(key) << ' ' << std::quoted(binding.assetId);
        const auto& current = ids.at(mesh->effectiveMaterialAsset().get());
        if (format == Format::WithBindings) buffer << ' ' << std::quoted(current);
        else check(current == binding.assetId);
        buffer << '\n';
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
    Prepared result;
    if (!prepare(in, scene, assets, Format::Original, result)) return false;
    result.publish();
    history.clear();
    return true;
}

bool ProjectMaterials::validate(std::istream& in, Scene& scene, AssetManager& assets) const {
    Prepared result;
    return prepare(in, scene, assets, Format::Original, result);
}

bool ProjectMaterials::prepare(std::istream& in, Scene& scene, AssetManager& assets, Format format,
    Prepared& result) const try {
    expect(in, "materials");
    const bool withBindings = format == Format::WithBindings;
    check(number<unsigned>(in) == (withBindings ? 2u : 1u) &&
        number<size_t>(in) == bases_.size() && number<size_t>(in) == slots_.size());
    std::map<std::string, Material> shared;
    for (size_t i = 0; i < bases_.size(); ++i) {
        expect(in, "asset");
        const auto key = quotedId(in);
        const auto& base = bases_.at(key);
        check(!shared.count(key));
        shared.emplace(key, readValues(in, assets).resolve(base.value));
    }
    std::map<std::string, Prepared::Local> local;
    for (size_t i = 0; i < slots_.size(); ++i) {
        expect(in, "slot");
        const auto key = quotedId(in);
        const auto& binding = slots_.at(key);
        check(!local.count(key) && quotedId(in) == binding.assetId);
        const auto assigned = withBindings ? quotedId(in) : binding.assetId;
        auto& update = local[key];
        update.asset = bases_.at(assigned).asset.lock();
        check(bool(update.asset));
        auto overrides = readValues(in, assets);
        if (!overrides.empty()) {
            update.instance = std::make_shared<MaterialInstance>(update.asset);
            update.instance->overrides = std::move(overrides);
        }
    }
    in >> std::ws;
    check(in.eof() && !in.bad());

    // 载图可能调用设备。最后才借用槽地址，发布前不能再运行会撤场的回调。
    for (auto& [key, value] : shared) {
        auto asset = bases_.at(key).asset.lock();
        check(bool(asset));
        result.shared.push_back({std::move(asset), std::move(value)});
    }
    for (const auto& [key, binding] : slots_) {
        auto& update = local.at(key);
        update.mesh = binding.target.resolve(scene);
        check(update.mesh && update.mesh->originalMaterialAsset() == bases_.at(binding.assetId).asset.lock());
        result.local.push_back(std::move(update));
    }
    return true;
} catch (const MissingImage& missing) {
    result.missingImage = missing.uri;
    return false;
} catch (const std::exception&) {
    return false;
}

void ProjectMaterials::Prepared::publish() noexcept {
    static_assert(std::is_nothrow_swappable_v<Material>);
    for (auto& change : shared) {
        auto& current = change.asset->material;
        // 名称属于资产元数据，材质段只恢复参数表中的值。
        current.name.swap(change.value.name);
        std::swap(current, change.value);
    }
    for (auto& update : local)
        update.mesh->publishMaterialBinding(std::move(update.asset), std::move(update.instance));
}

NAMESPACE_END
