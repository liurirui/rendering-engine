#pragma once

#include "MeshEditing.h"
#include <iosfwd>
#include <map>
#include <string>
#include <vector>

NAMESPACE_START

using ProjectMeshSlots = std::map<std::string, MeshTarget>;

// 文档负责提供稳定槽键。读取只准备候选，待其他段的设备操作完成后在同一场景线程复核并发布。
class ProjectMeshes {
public:
    static bool write(std::ostream& out, Scene& scene, const ProjectMeshSlots& slots);
    // 保存临时文件时仅在 CPU 回放验证，不能发布该次读取的结果。
    bool read(std::istream& in, Scene& scene, AssetManager& assets, const ProjectMeshSlots& slots, bool validateOnly);
    const std::string& error() const { return error_; }
    bool ready(Scene& scene) const;
    void publish(Scene& scene) noexcept;

private:
    struct Pending {
        MeshTarget target;
        std::shared_ptr<const ModelAsset> model;
        std::shared_ptr<const MeshAsset> before;
        std::shared_ptr<MeshResource> resource;
        std::uint64_t revision;
        std::optional<MeshRange> range;
        std::size_t lod;
        bool visible;

        std::size_t group;
        std::shared_ptr<const MeshAsset> next;
        std::size_t nextLod;
        bool nextVisible;
    };
    std::string error_;
    std::vector<Pending> pending_;
    std::optional<std::uint64_t> sceneId_;
    bool validateOnly_ = false;
};

NAMESPACE_END
