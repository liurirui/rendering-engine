#include "IBLCache.h"

#include <RHI/RenderContext.h>
#include <algorithm>

NAMESPACE_START

namespace {

bool sameTextureRecipe(const TextureDesc& a, const TextureDesc& b) {
    return a.width == b.width && a.height == b.height && a.kind == b.kind && a.mipLevels == b.mipLevels &&
        a.format == b.format && a.usage == b.usage && a.sampler == b.sampler && a.samples == b.samples;
}

bool available(const std::shared_ptr<const FrameSubmission>& submission, const std::shared_ptr<const FrameSubmission>& recording) {
    return !submission || submission == recording || submission->submitted;
}

} // 匿名命名空间结束

bool IBLEnvironmentKey::operator==(const IBLEnvironmentKey& other) const {
    return programs == other.programs && sourceSampler == other.sourceSampler &&
        std::equal(textures.begin(), textures.end(), other.textures.begin(), sameTextureRecipe) &&
        (hdr == other.hdr || (hdr && other.hdr && *hdr == *other.hdr));
}

bool IBLBrdfKey::operator==(const IBLBrdfKey& other) const {
    return program == other.program && sameTextureRecipe(texture, other.texture);
}

IBLEnvironmentMaps IBLCache::findEnvironment(const IBLEnvironmentKey& key, const std::shared_ptr<const FrameSubmission>& recording) {
    const auto found = std::find_if(environments_.begin(), environments_.end(), [&](const EnvironmentEntry& entry) {
        return entry.key == key && available(entry.submission, recording);
    });
    if (found == environments_.end()) return {};
    environments_.splice(environments_.begin(), environments_, found);
    ++stats_.environmentHits;
    return found->maps;
}

std::shared_ptr<const Texture2D> IBLCache::findBrdf(const IBLBrdfKey& key, const std::shared_ptr<const FrameSubmission>& recording) {
    if (!brdf_ || !(brdf_->key == key) || !available(brdf_->submission, recording)) return {};
    ++stats_.brdfHits;
    return brdf_->texture;
}

void IBLCache::storeEnvironment(IBLEnvironmentKey key, IBLEnvironmentMaps maps, std::shared_ptr<const FrameSubmission> recording) {
    constexpr std::size_t maxEnvironments = 4;
    environments_.remove_if([&](const EnvironmentEntry& entry) { return entry.key == key; });
    environments_.push_front({std::move(key), std::move(maps), std::move(recording)});
    if (environments_.size() > maxEnvironments) environments_.pop_back();
    ++stats_.environmentBakes;
}

void IBLCache::storeBrdf(IBLBrdfKey key, std::shared_ptr<const Texture2D> texture, std::shared_ptr<const FrameSubmission> recording) {
    brdf_ = BrdfEntry{std::move(key), std::move(texture), std::move(recording)};
    ++stats_.brdfBakes;
}

NAMESPACE_END
