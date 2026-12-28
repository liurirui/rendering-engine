#include "MeshBVH.h"
#include "AssetTypes.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

NAMESPACE_START

namespace {

bool finiteVector(const glm::dvec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

int largestAxis(const glm::dvec3& v) {
    const int axis = v.x >= v.y ? 0 : 1;
    return v[axis] >= v.z ? axis : 2;
}

struct Ray {
    glm::dvec3 origin;
    glm::dvec3 direction;
    int axis;

    static std::optional<Ray> make(const glm::dvec3& origin, const glm::dvec3& direction) {
        if (!finiteVector(origin) || !finiteVector(direction)) return std::nullopt;
        // 用最大分量的绝对值缩放，避免长度平方在极端非均匀缩放下溢出或下溢。
        const int axis = largestAxis(glm::abs(direction));
        const double scale = std::abs(direction[axis]);
        if (scale == 0) return std::nullopt;
        return Ray{origin, direction / scale, axis};
    }

    std::optional<double> entry(const Bounds& bounds) const {
        if (!bounds.isValid() || !finiteVector(bounds.min) || !finiteVector(bounds.max)) return std::nullopt;
        double nearT = 0;
        double farT = std::numeric_limits<double>::infinity();
        for (int i = 0; i < 3; ++i) {
            // 极小但非零的分量仍可能穿过远处的包围盒。
            if (direction[i] == 0) {
                if (origin[i] < bounds.min[i] || origin[i] > bounds.max[i]) return std::nullopt;
                continue;
            }
            double a = (bounds.min[i] - origin[i]) / direction[i];
            double b = (bounds.max[i] - origin[i]) / direction[i];
            if (a > b) std::swap(a, b);
            nearT = (std::max)(nearT, a);
            farT = (std::min)(farT, b);
            if (nearT > farT) return std::nullopt;
        }
        return nearT;
    }

    // 沿射线投影到垂直于主轴的平面。射线投影为原点，共用边在两个三角形中
    // 使用同一对端点计算有向面积，反向时只改变符号，边界点也参与同距裁决。
    glm::dvec2 project(const glm::dvec3& point) const {
        const int x = (axis + 1) % 3;
        const int y = (axis + 2) % 3;
        const auto delta = point - origin;
        const double t = delta[axis] / direction[axis];
        return {delta[x] - direction[x] * t, delta[y] - direction[y] * t};
    }
};

double signedArea(const glm::dvec2& a, const glm::dvec2& b) {
    return a.x * b.y - a.y * b.x;
}

struct Triangle {
    glm::dvec3 a, b, c;
};

std::optional<Triangle> triangleAt(const MeshAsset& mesh, std::uint32_t face) {
    const auto* indices = mesh.indices.data() + face * 3;
    for (int i = 0; i < 3; ++i) {
        if (indices[i] >= mesh.vertices.size() || (mesh.indexType == IndexType::UInt16 &&
            indices[i] > (std::numeric_limits<std::uint16_t>::max)())) return std::nullopt;
    }
    return Triangle{mesh.vertices[indices[0]].position, mesh.vertices[indices[1]].position,
        mesh.vertices[indices[2]].position};
}

struct Intersection {
    glm::dvec3 position;
    glm::dvec3 weights;
    double distance;
};

std::optional<Intersection> intersectTriangle(const Ray& ray, const Triangle& triangle) {
    const auto a = ray.project(triangle.a);
    const auto b = ray.project(triangle.b);
    const auto c = ray.project(triangle.c);
    const glm::dvec3 areas(signedArea(b, c), signedArea(c, a), signedArea(a, b));
    const double total = areas.x + areas.y + areas.z;
    if (!std::isfinite(total) || total == 0) return std::nullopt;
    if ((areas.x < 0 || areas.y < 0 || areas.z < 0) &&
        (areas.x > 0 || areas.y > 0 || areas.z > 0)) return std::nullopt;
    // 用尚未归一化的有向面积求主轴交点。先除后加会把斜面上的起点舍入到射线背后。
    const int k = ray.axis;
    const auto terms = areas * (glm::dvec3(triangle.a[k], triangle.b[k], triangle.c[k]) - ray.origin[k]);
    const double sum = terms.x + terms.y + terms.z;
    const double magnitude = std::abs(terms.x) + std::abs(terms.y) + std::abs(terms.z);
    if (!std::isfinite(magnitude)) return std::nullopt;
    const double error = 8 * std::numeric_limits<double>::epsilon() * magnitude;
    const double distance = std::abs(sum) <= error ? 0.0 : sum / (total * ray.direction[k]);
    if (distance < 0 || !std::isfinite(distance)) return std::nullopt;
    // 命中点沿三角形边插值，避免从远处的射线起点回推时丢失平面坐标。
    const auto point = triangle.a + ((triangle.b - triangle.a) * areas.y +
        (triangle.c - triangle.a) * areas.z) / total;
    return Intersection{distance == 0 ? ray.origin : point, areas / total, distance};
}

} // 匿名命名空间结束

bool sameHitDistance(double a, double b) {
    return std::isfinite(a) && std::isfinite(b) &&
        std::abs(a - b) <= 8 * std::numeric_limits<double>::epsilon() * (std::max)(std::abs(a), std::abs(b));
}

bool intersectsBounds(const Bounds& bounds, const glm::dvec3& origin, const glm::dvec3& direction) {
    const auto ray = Ray::make(origin, direction);
    return ray && ray->entry(bounds).has_value();
}

std::optional<glm::dvec3> firstBoundsPoint(const Bounds& bounds, const glm::dvec3& origin, const glm::dvec3& direction) {
    const auto ray = Ray::make(origin, direction);
    const auto distance = ray ? ray->entry(bounds) : std::nullopt;
    if (!distance || !std::isfinite(*distance)) return {};
    const auto point = ray->origin + *distance * ray->direction;
    if (!finiteVector(point)) return {};
    return point;
}

const Bounds& MeshBVH::bounds() const {
    static const Bounds empty;
    return nodes_.empty() ? empty : nodes_.front().bounds;
}

bool MeshBVH::build(const MeshAsset& mesh) {
    if (mesh.indices.size() % 3 || mesh.indices.size() > (std::numeric_limits<std::uint32_t>::max)() ||
        (mesh.indexType != IndexType::UInt16 && mesh.indexType != IndexType::UInt32)) return false;
    for (const auto& vertex : mesh.vertices)
        if (!finiteVector(vertex.position)) return false;

    MeshBVH next;
    const auto faceCount = static_cast<std::uint32_t>(mesh.indices.size() / 3);
    next.faces_.reserve(faceCount);
    std::vector<glm::vec3> centers(faceCount);
    for (std::uint32_t face = 0; face < faceCount; ++face) {
        const auto triangle = triangleAt(mesh, face);
        if (!triangle) return false;
        const auto& t = *triangle;
        if (glm::cross(t.b - t.a, t.c - t.a) == glm::dvec3(0)) continue;
        centers[face] = glm::vec3((t.a + t.b + t.c) / 3.0);
        next.faces_.push_back(face);
    }

    // 沿重心分布最宽的轴按中位数拆分。同心面也会均衡拆开，递归深度只随面数对数增长。
    const auto split = [&](auto&& self, std::uint32_t first, std::uint32_t end) -> std::uint32_t {
        const auto index = static_cast<std::uint32_t>(next.nodes_.size());
        next.nodes_.emplace_back();
        Node node;
        constexpr std::uint32_t leafSize = 8;
        if (end - first <= leafSize) {
            node.first = first;
            node.count = end - first;
            for (auto i = first; i < end; ++i) {
                const auto offset = next.faces_[i] * 3;
                for (unsigned j = 0; j < 3; ++j)
                    node.bounds.encapsulate(mesh.vertices[mesh.indices[offset + j]].position);
            }
        } else {
            Bounds spread;
            for (auto i = first; i < end; ++i) spread.encapsulate(centers[next.faces_[i]]);
            const int axis = largestAxis(glm::dvec3(spread.max) - glm::dvec3(spread.min));
            const auto middle = first + (end - first) / 2;
            const auto start = next.faces_.begin();
            std::nth_element(start + first, start + middle, start + end, [&](auto a, auto b) {
                return centers[a][axis] < centers[b][axis];
            });
            node.left = self(self, first, middle);
            node.right = self(self, middle, end);
            node.bounds = next.nodes_[node.left].bounds;
            node.bounds.encapsulate(next.nodes_[node.right].bounds.min);
            node.bounds.encapsulate(next.nodes_[node.right].bounds.max);
        }
        next.nodes_[index] = node;
        return index;
    };
    if (!next.faces_.empty()) split(split, 0, static_cast<std::uint32_t>(next.faces_.size()));
    *this = std::move(next);
    return true;
}

bool MeshBVH::mayOverlap(const MeshAsset& mesh, const glm::mat4& world, const Bounds& box) const {
    const auto overlaps = [&](const Bounds& bounds) {
        return !bounds.isValid() || !(glm::any(glm::lessThan(bounds.max, box.min)) ||
            glm::any(glm::greaterThan(bounds.min, box.max)));
    };
    const auto visit = [&](auto&& self, std::uint32_t index) -> bool {
        const Node& node = nodes_[index];
        if (!overlaps(node.bounds.transformed(world))) return false;
        if (!node.count) return self(self, node.left) || self(self, node.right);
        // 封闭外壳的叶节点可能同时包含相对的两面，必须逐面排除中间的空域。
        for (auto i = node.first; i < node.first + node.count; ++i) {
            Bounds triangle;
            for (unsigned j = 0; j < 3; ++j) {
                const auto vertex = mesh.indices[faces_[i] * 3 + j];
                triangle.encapsulate(glm::vec3(world * glm::vec4(mesh.vertices[vertex].position, 1.f)));
            }
            if (overlaps(triangle)) return true;
        }
        return false;
    };
    return !box.isValid() || (!nodes_.empty() && visit(visit, 0));
}

std::optional<LocalMeshHit> MeshBVH::intersect(const MeshAsset& mesh, MeshRange range,
    const glm::dvec3& origin, const glm::dvec3& direction) const {
    if (nodes_.empty() || !range.indexCount || !range.valid(mesh.indices.size())) return std::nullopt;
    const auto ray = Ray::make(origin, direction);
    if (!ray || !ray->entry(bounds())) return std::nullopt;
    const auto firstFace = range.firstIndex / 3;
    const auto endFace = firstFace + range.indexCount / 3;
    std::optional<LocalMeshHit> hit;
    double closest = std::numeric_limits<double>::infinity();
    const auto visit = [&](auto&& self, std::uint32_t index) -> void {
        const auto& node = nodes_[index];
        if (!node.count) {
            auto left = node.left;
            auto right = node.right;
            auto a = ray->entry(nodes_[left].bounds);
            auto b = ray->entry(nodes_[right].bounds);
            if (a && b && *b < *a) {
                std::swap(left, right);
                std::swap(a, b);
            }
            if (a && (*a <= closest || sameHitDistance(*a, closest))) self(self, left);
            if (b && (*b <= closest || sameHitDistance(*b, closest))) self(self, right);
            return;
        }
        for (auto i = node.first; i < node.first + node.count; ++i) {
            const auto face = faces_[i];
            if (face < firstFace || face >= endFace) continue;
            const auto triangle = triangleAt(mesh, face);
            if (!triangle) continue;
            const auto result = intersectTriangle(*ray, *triangle);
            if (!result) continue;
            const double distance = result->distance;
            if (hit && (sameHitDistance(distance, closest) ? hit->face < face : distance > closest)) continue;
            closest = distance;
            hit = LocalMeshHit{face, result->position, result->weights};
        }
    };
    visit(visit, 0);
    return hit;
}

NAMESPACE_END
