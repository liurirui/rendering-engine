#pragma once

#include "MeshRange.h"
#include <Base/Bounds.h>
#include <optional>
#include <vector>

NAMESPACE_START

struct MeshAsset;

struct LocalMeshHit {
    std::uint32_t face; // 在整个索引缓冲中的三角形序号，从零开始。
    glm::dvec3 position;
    glm::dvec3 barycentric; // 按该面三个索引的顺序排列。
};

// 包围盒、原点与方向须在同一坐标系内。方向无需归一化，零向量无效。
bool intersectsBounds(const Bounds& bounds, const glm::dvec3& origin, const glm::dvec3& direction);
std::optional<glm::dvec3> firstBoundsPoint(const Bounds& bounds, const glm::dvec3& origin, const glm::dvec3& direction);

// 只在双精度舍入量级内按同距处理。调用方用稳定身份裁决同距命中。
bool sameHitDistance(double a, double b);

class MeshBVH {
public:
    // 只保留局部包围盒、树结构和面序号。输入非法时保持原树，空网格和全退化网格得到空树。
    bool build(const MeshAsset& mesh);
    const Bounds& bounds() const;
    std::size_t storageBytes() const {
        return nodes_.size() * sizeof(Node) + faces_.size() * sizeof(std::uint32_t);
    }
    // 借用非退化面序号，顺序由建树决定，重建后失效。
    const std::vector<std::uint32_t>& activeFaces() const { return faces_; }

    // 用世界空间的盒查询同一版本的整个网格。逐面包围盒仍可能误报，只有返回 false 才能排除相交。
    bool mayOverlap(const MeshAsset& mesh, const glm::mat4& world, const Bounds& box) const;

    // 查询须使用建树时的几何版本。位置或索引改变后应重建。局部射线无需归一化，
    // 双面命中取射线正向最近点，包含原点，等距时取整个索引缓冲中序号较小的面。
    std::optional<LocalMeshHit> intersect(const MeshAsset& mesh, MeshRange range,
        const glm::dvec3& origin, const glm::dvec3& direction) const;

private:
    struct Node {
        Bounds bounds;
        std::uint32_t left = 0;
        std::uint32_t right = 0;
        // 叶节点引用 faces_ 的连续区间。内部节点的 count 为零。
        std::uint32_t first = 0;
        std::uint32_t count = 0;
    };
    std::vector<Node> nodes_;
    std::vector<std::uint32_t> faces_;
};

NAMESPACE_END
