#include "MaterialTextures.h"

NAMESPACE_START
namespace {
Material editedValue(const MaterialTarget& target, const Mesh& mesh) {
    return target.scope() == MaterialScope::Shared ? mesh.effectiveMaterialAsset()->material : mesh.resolvedMaterial();
}

bool hasOverride(const MaterialTarget& target, const Mesh& mesh, std::string_view id) {
    return target.scope() == MaterialScope::Instance && mesh.materialInstance() && mesh.materialInstance()->overrides.find(id);
}
}

bool MaterialTextures::choose(Scene& scene, const MaterialTarget& target, std::string_view id, bool orm) {
    if (busy()) return false;
    const auto* mesh = target.resolve(scene);
    const auto* parameter = materialParameter(id);
    if (!mesh || !parameter || parameter->semantic == TextureSemantic::None ||
        (orm && parameter->semantic != TextureSemantic::MetallicRoughness)) return false;
    const Material material = editedValue(target, *mesh);
    if (!parameter->appliesTo(material)) return false;
    Pending next{target, mesh->materialBindingRevision()};
    const auto capture = [&](const MaterialParameter* field) {
        next.slots.push_back({field, std::get<MaterialTexture>(field->read(material)),
            hasOverride(target, *mesh, field->id)});
    };
    capture(parameter);
    if (orm) capture(materialParameter("map.occlusion"));
    request_ = std::move(next);
    status_ = "Choose an image";
    return true;
}

bool MaterialTextures::current(Scene& scene) const {
    const auto* mesh = request_->target.resolve(scene);
    if (!mesh || mesh->materialBindingRevision() != request_->bindingRevision) return false;
    const auto material = editedValue(request_->target, *mesh);
    for (const auto& slot : request_->slots) {
        const auto& field = *slot.parameter;
        if (!field.appliesTo(material) || slot.previous != std::get<MaterialTexture>(field.read(material)) ||
            hasOverride(request_->target, *mesh, field.id) != slot.overridden) return false;
    }
    return true;
}

bool MaterialTextures::finish(const char* status) {
    request_.reset();
    status_ = status;
    return false;
}

bool MaterialTextures::start(TextureSource source, SamplerInfo sampler) {
    const bool srgb = request_->slots.front().parameter->domain == MaterialDomain::SRGB;
    try {
        const auto ticket = queue_.requestTexture({std::move(source), srgb, sampler});
        if (!ticket) return finish("Image request rejected. Check sampler settings or retry.");
        request_->ticket = *ticket;
    } catch (const std::exception&) {
        return finish("Could not schedule image");
    }
    status_ = "Loading image";
    return true;
}

bool MaterialTextures::select(Scene& scene, std::string path) {
    if (!choosing()) return false;
    if (!current(scene)) return finish("Target changed. Image not applied.");
    SamplerInfo sampler;
    sampler.mipmapMode = MipmapMode::Linear;
    if (const auto& previous = request_->slots.front().previous) sampler = previous->desc().sampler;
    return start({std::move(path)}, sampler);
}

bool MaterialTextures::resample(Scene& scene, const MaterialTarget& target, std::string_view id, SamplerInfo sampler) {
    if (!choose(scene, target, id)) return false;
    const auto origin = assets_.textureSource(request_->slots.front().previous);
    if (!origin) return finish("This texture has no file source.");
    return start(*origin, sampler);
}

void MaterialTextures::cancel() {
    if (choosing()) finish("Image selection cancelled");
    else if (request_ && queue_.cancelTexture(request_->ticket)) status_ = "Cancelling image";
}

bool MaterialTextures::poll(Scene& scene, EditHistory& history) {
    if (!request_ || choosing()) return false;
    if (!current(scene)) cancel();
    auto result = queue_.pollTexture();
    if (!result) return false;
    if (result->ticket != request_->ticket || !current(scene)) return finish("Target changed. Image not applied.");
    if (result->status == ModelStatus::Cancelled) return finish("Image cancelled");
    if (!result->texture) return finish("Image load failed. Check the file and its revision.");
    // ORM 共享一张线性图，R 写入遮蔽，G/B 写入粗糙度和金属度，两项一起撤销。
    std::vector<MaterialEdit> edits;
    for (const auto& slot : request_->slots)
        edits.push_back({std::string(slot.parameter->id), result->texture});
    const bool changed = editMaterial(history, scene, request_->target, edits);
    finish(changed ? "Image applied" : "No change or incompatible image");
    return changed;
}

NAMESPACE_END
