#include "RigidInstancing.h"
#include "DeformationDraw.h"
#include "RenderQueueBuilder.h"
#include <Assets/MeshResource.h>
#include <RHI/RenderContext.h>
#include <RHI/Shader.h>
#include <array>

NAMESPACE_START

namespace {

bool mirrored(const RenderItem& item) {
    return glm::determinant(glm::mat3(item.worldMatrix)) < 0.f;
}

// 材质快照按视图共享。即使来源资产相同，不同覆盖、索引段、绕序和速度有效位也不能共用一次绑定。
bool compatible(const RenderItem& a, const RenderItem& b, bool velocity) {
    return !b.deformation && !b.transparent && a.meshResource == b.meshResource && a.range == b.range &&
        a.material == b.material && a.shader.name == b.shader.name && a.shader.defines == b.shader.defines &&
        a.supportsNormalMapping == b.supportsNormalMapping && a.receiveShadows == b.receiveShadows &&
        (!velocity || bool(a.previousWorldMatrix) == bool(b.previousWorldMatrix)) && mirrored(a) == mirrored(b);
}

} // 匿名命名空间结束

std::size_t drawRenderRun(RenderContext& context, const Shader& shader, const std::vector<RenderItem>& items,
    std::size_t first, bool enabled, InstancingStats* stats, const glm::mat4* previousClipFromWorld, const Frustum* lightFrustum) {
    const auto& item = items[first];
    const bool previous = previousClipFromWorld && item.previousWorldMatrix;
    if (enabled && !item.transparent && !item.deformation && item.shader.name == ShaderLibrary::DefaultLitShaderName()) {
        constexpr auto capacity = ShaderLibrary::rigidInstanceCapacity;
        std::uint32_t count = 1;
        while (count < capacity && first + count < items.size()) {
            const auto& next = items[first + count];
            if (!compatible(item, next, previousClipFromWorld != nullptr) ||
                (lightFrustum && !lightFrustum->intersects(next.worldBounds))) break;
            ++count;
        }
        if (count > 1) {
            std::array<glm::mat4, capacity> models, clips;
            for (std::uint32_t i = 0; i < count; ++i) {
                const auto& instance = items[first + i];
                models[i] = instance.worldMatrix;
                if (previous) clips[i] = *previousClipFromWorld * *instance.previousWorldMatrix;
            }
            const auto* geometry = item.meshResource->geometry();
            // 自定义替换或热重载可能不再提供实例参数。失败时只消费首项，后续项重新绑定各自状态。
            if (geometry && shader.setMat4Array("instanceModels[0]", models.data(), count) &&
                (!previous || shader.setMat4Array("instancePreviousClips[0]", clips.data(), count)) &&
                context.drawIndexedInstanced(*geometry, item.range.firstIndex, item.range.indexCount, count)) {
                if (stats) {
                    ++stats->draws;
                    stats->instances += count;
                }
                return count;
            }
        }
    }
    drawRenderItem(context, shader, item, previous);
    if (stats) ++stats->singles;
    return 1;
}

NAMESPACE_END
