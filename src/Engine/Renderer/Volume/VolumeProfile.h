#pragma once

#include <Renderer/RenderFrameOptions.h>
#include <iosfwd>

NAMESPACE_START

// 对渲染帧的参数副本应用 Volume。相同优先级使用列表中的原顺序。
void applyVolumeProfiles(RenderFrameOptions& options, const glm::vec3& viewPosition);
void captureVolumeProfile(VolumeProfile& volume, const RenderFrameOptions& options);

// 文本保存当前 Volume 列表。读取完整验证后才替换目标列表。
bool writeVolumeProfiles(std::ostream& output, const std::vector<VolumeProfile>& profiles);
bool readVolumeProfiles(std::istream& input, std::vector<VolumeProfile>& destination);

NAMESPACE_END
