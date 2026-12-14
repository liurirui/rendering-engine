#include "FroxelLocalMedia.h"

#include <Base/Camera.h>
#include <algorithm>
#include <cmath>
#include <limits>

NAMESPACE_START

namespace {

struct TileRectangle {
    glm::uvec2 first;
    glm::uvec2 last; // 两端均包含。
};

bool finite(const glm::mat4& matrix) {
    for (int column = 0; column < 4; ++column)
        for (int row = 0; row < 4; ++row)
            if (!std::isfinite(matrix[column][row])) return false;
    return true;
}

bool validAlbedo(glm::vec3 rgb) {
    for (int channel = 0; channel < 3; ++channel)
        if (!(rgb[channel] >= 0.f && rgb[channel] <= 1.f)) return false;
    return true;
}

std::optional<TileRectangle> projectedTiles(const glm::mat4& worldFromLocal, const CameraView& view,
    glm::uvec2 sceneExtent, glm::uvec2 tileExtent, std::uint32_t tileSize, float maxDistance) {
    const Bounds localBounds{glm::vec3(-1.f), glm::vec3(1.f)};
    auto bounds = localBounds.transformed(view.view * worldFromLocal);
    if (bounds.min.z >= 0.f || bounds.max.z < -maxDistance) return {};
    // 首段从相机开始。跨近面的包围盒保守覆盖屏幕，以保留眼前但位于近面以内的介质。
    if (bounds.max.z >= -Camera::nearPlane) return TileRectangle{{0, 0}, tileExtent - 1u};
    bounds.min.z = (std::max)(-maxDistance, bounds.min.z);

    glm::vec2 ndcMin((std::numeric_limits<float>::infinity)()), ndcMax = -ndcMin;
    for (int corner = 0; corner < 8; ++corner) {
        const glm::vec4 point(corner & 1 ? bounds.max.x : bounds.min.x,
            corner & 2 ? bounds.max.y : bounds.min.y, corner & 4 ? bounds.max.z : bounds.min.z, 1.f);
        const glm::vec4 clip = view.projection * point;
        const glm::vec2 ndc = glm::vec2(clip) / clip.w;
        if (!std::isfinite(ndc.x) || !std::isfinite(ndc.y)) return TileRectangle{{0, 0}, tileExtent - 1u};
        ndcMin = glm::min(ndcMin, ndc);
        ndcMax = glm::max(ndcMax, ndc);
    }
    if (glm::any(glm::greaterThan(ndcMin, glm::vec2(1.f))) || glm::any(glm::lessThan(ndcMax, glm::vec2(-1.f)))) return {};
    const auto tileAt = [&](glm::vec2 ndc) {
        const glm::vec2 uv = glm::clamp(.5f * ndc + .5f, 0.f, 1.f);
        return glm::min(glm::uvec2(uv * glm::vec2(sceneExtent)) / tileSize, tileExtent - 1u);
    };
    return TileRectangle{tileAt(ndcMin), tileAt(ndcMax)};
}

template<class Visitor>
void forEachColumn(const TileRectangle& rect, std::uint32_t tileStride, Visitor visit) {
    for (auto y = rect.first.y; y <= rect.last.y; ++y)
        for (auto x = rect.first.x; x <= rect.last.x; ++x) visit(y * tileStride + x);
}

}

// 与 froxel_fog_storage.glsl 中的 std430 列主序声明配对。
static_assert(sizeof(FroxelMediumData) == 112 && offsetof(FroxelMediumData, localFromWorld) == 0 &&
    offsetof(FroxelMediumData, albedoExtinction) == 64 && offsetof(FroxelMediumData, shapeNoise) == 80 &&
    offsetof(FroxelMediumData, phaseAmbient) == 96);

std::optional<FroxelLocalMedia> buildFroxelLocalMedia(const std::vector<RenderFogMedium>& entries, const CameraView& view,
    glm::uvec2 sceneExtent, glm::uvec2 tileExtent, std::uint32_t tileSize, float maxDistance, float sceneSeconds, std::uint64_t maxStorageBytes) {
    FroxelLocalMedia data;
    std::vector<TileRectangle> rectangles;
    const std::uint64_t columns = std::uint64_t(tileExtent.x) * tileExtent.y;
    const std::uint64_t wordLimit = (std::min)(maxStorageBytes / sizeof(std::uint32_t), std::uint64_t(UINT32_MAX));
    std::uint64_t words = columns + 1;
    for (const auto& [medium, worldFromLocal] : entries) {
        if (!(medium.extinction > 0.f && medium.extinction <= 65000.f) || !validAlbedo(medium.scatteringAlbedo) ||
            !(medium.noiseStrength >= 0.f && medium.noiseStrength <= 1.f) || !std::isfinite(medium.noiseFrequency) ||
            medium.noiseFrequency < 0.f || !finite(worldFromLocal) ||
            glm::vec4(worldFromLocal[0].w, worldFromLocal[1].w, worldFromLocal[2].w, worldFromLocal[3].w) != glm::vec4(0, 0, 0, 1)) continue;
        if (medium.shape != FogMediumShape::Box && medium.shape != FogMediumShape::Sphere) continue;
        float feather = -1.f;
        glm::vec4 phaseAmbient(0.f, 0.f, 0.f, 1.f);
        if (medium.profile) {
            const auto& profile = *medium.profile;
            if (!(profile.feather >= 0.f && profile.feather <= 1.f && profile.ambient >= 0.f && profile.ambient <= 1.f)
                || medium.noiseFrequency > 1024.f || !std::isfinite(profile.velocity.x) ||
                !std::isfinite(profile.velocity.y) || !std::isfinite(profile.velocity.z)) continue;
            feather = profile.feather;
            phaseAmbient.w = profile.ambient;
            // 噪声格每 256 格重复。先用双精度约去整周期，长时间运行仍能保留格内的小数。
            if (std::isfinite(sceneSeconds)) {
                for (int axis = 0; axis < 3; ++axis)
                    phaseAmbient[axis] = float(std::fmod(-double(sceneSeconds) * profile.velocity[axis] * medium.noiseFrequency, 256.));
            }
        }
        const float determinant = glm::determinant(glm::mat3(worldFromLocal));
        if (!std::isfinite(determinant) || determinant == 0.f) continue;
        const glm::mat4 localFromWorld = glm::inverse(worldFromLocal);
        if (!finite(localFromWorld)) continue;
        const auto rect = projectedTiles(worldFromLocal, view, sceneExtent, tileExtent, tileSize, maxDistance);
        if (!rect) continue;
        const glm::uvec2 size = rect->last - rect->first + 1u;
        const std::uint64_t references = std::uint64_t(size.x) * size.y;
        if (words > wordLimit || references > wordLimit - words || data.media.size() >= maxStorageBytes / sizeof(FroxelMediumData)) return {};
        words += references;
        rectangles.push_back(*rect);
        data.media.push_back({localFromWorld, {medium.scatteringAlbedo, medium.extinction},
            {medium.shape == FogMediumShape::Sphere ? 1.f : 0.f, medium.noiseStrength, medium.noiseFrequency, feather}, phaseAmbient});
    }
    if (rectangles.empty()) return data;

    data.tileTable.resize(static_cast<std::size_t>(words));
    const auto headerWords = static_cast<std::uint32_t>(columns + 1);
    std::vector<std::uint32_t> cursor(headerWords - 1);
    for (const auto& rect : rectangles)
        forEachColumn(rect, tileExtent.x, [&](auto tile) { ++cursor[tile]; });
    auto offset = headerWords;
    for (std::size_t tile = 0; tile < cursor.size(); ++tile) {
        data.tileTable[tile] = offset;
        offset += cursor[tile];
        cursor[tile] = data.tileTable[tile];
    }
    data.tileTable[cursor.size()] = offset;
    for (std::uint32_t medium = 0; medium < rectangles.size(); ++medium)
        forEachColumn(rectangles[medium], tileExtent.x, [&](auto tile) { data.tileTable[cursor[tile]++] = medium; });
    return data;
}

NAMESPACE_END
