#pragma once

#include <Base/Constants.h>
#include <Base/Bounds.h>
#include "MeshResource.h"
#include "MeshBVH.h"
#include "MeshBasis.h"
#include "MeshRange.h"
#include "AssetIdentity.h"
#include "Material.h"
#include "ModelAnimation.h"
#include "ModelDeformation.h"
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <glm/glm.hpp>

NAMESPACE_START

struct MeshLevel {
    MeshRange range;
    // 仅包围该级有效三角形的局部坐标。空段和全退化段没有有效包围盒。
    Bounds bounds;
    std::size_t degenerateFaces = 0;
    // 相对最高精度表面的局部空间偏差上界。首级为零，后续级全为零表示只允许手动选级。
    float geometricError = 0.f;
};

struct MeshPrimitive {
    // 在同一网格内按稳定 ID 区分子网格，多个子网格可以共用一个材质槽。
    std::string id;
    std::string materialSlot;
    std::vector<MeshLevel> levels; // 从 LOD 0 开始，各级共用网格的顶点和索引缓冲。
};

struct MeshAsset {
    // MeshAsset 只描述导入后的共享 CPU 几何、局部包围盒和材质引用；resource 是可共享的 GPU 表示。
    std::string name;
    std::vector<MeshVertex> vertices;
    std::vector<unsigned int> indices;
    Bounds localBounds;
    // 导入网格提供的绘制初值。风动为局部高度每增加一米对应的最大横向位移（米）。
    float windBend = 0.f;
    bool castShadows = true;
    bool hasNormals = false;
    bool hasTexCoords = false;
    bool hasTangents = false;
    std::shared_ptr<MaterialAsset> material;
    std::shared_ptr<MeshResource> resource;
    // 只用于跨版本匹配，缺名或重复名称保留空键。
    std::string meshKey;
    std::string materialKey;
    bool hasTexCoords1 = false;
    IndexType indexType = IndexType::UInt32;
    bool hasSkin = false;
    std::shared_ptr<const MeshBVH> bvh;
    // 未声明子网格时沿用整网格与原有 material。
    std::vector<MeshPrimitive> primitives;
    std::map<std::string, std::shared_ptr<MaterialAsset>> materials;
    std::size_t degenerateFaces = 0; // 按索引缓冲计数，重叠范围不会重复统计。
    // 从同一来源版本开始按顺序回放。面号和范围不跨来源版本复用。
    std::vector<MeshBasisEdit> basisEdits;
    // 绑定数据按源顶点编号关联。基底编辑产生几何候选时继续共享同一份只读形变数据。
    std::shared_ptr<const MeshDeformation> deformation;
    // 返回值借用自 primitives，修改容器后应按 ID 重新查询。
    const MeshPrimitive* primitive(const std::string& id) const;
    // 发布后几何只读。在候选副本上重建 BVH、包围盒和统计，校验失败时丢弃候选。
    bool rebuildGeometry();
    std::size_t uploadBytes() const {
        return vertices.size() * sizeof(MeshVertex) + indices.size() * indexSize(indexType);
    }
};

struct ModelNodeAsset {
    // localTransform 保存 Assimp 节点矩阵，不能在实例化时丢弃，否则 FBX/glTF 层级会变形。
    std::string name;
    glm::mat4 localTransform = glm::mat4(1.0f);
    std::vector<size_t> meshIndices;
    std::vector<std::shared_ptr<ModelNodeAsset>> children;
    // 自动生成的序号名称仍可显示，但不能用于跨版本匹配该节点及其后代。
    bool generatedName = false;
    ModelNodeIndex index = noModelNode;
    ModelNodeIndex parentIndex = noModelNode;
    // 段内含名称长度和同名序号，名称中的分隔符不改变路径边界。
    std::string sourceNodePath;
    std::optional<std::size_t> gltfNodeIndex;
    // 节点级初始权重按 morph 目标顺序保存。缺省时继承挂接网格的默认权重。
    std::optional<std::vector<float>> morphWeightOverrides;
    // glTF 的原始局部 TRS 保留带符号和零轴缩放，也供缺轨时补入原始分量。
    std::optional<ModelNodeTrs> sourceRestTrs;
};

struct ModelAsset : std::enable_shared_from_this<ModelAsset> {
    ModelVersion version;
    std::string sourcePath;
    size_t transformedNodeCount = 0;
    std::vector<std::shared_ptr<MeshAsset>> meshes;
    std::vector<std::shared_ptr<MaterialAsset>> materials;
    std::shared_ptr<ModelNodeAsset> root;
    // 与 root 指向同一批节点。父节点位于子节点之前，供姿态求值按顺序遍历。
    std::vector<std::shared_ptr<const ModelNodeAsset>> nodes;
    // 导入的局部动画轨由模型版本持有，实例播放时钟归场景管理。
    std::vector<ModelAnimationClip> animations;
};

NAMESPACE_END
