#pragma once

#include <Base/Constants.h>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>
#include <glm/glm.hpp>

NAMESPACE_START

struct MeshVertex;

using ModelNodeIndex = std::size_t;
inline constexpr ModelNodeIndex noModelNode = (std::numeric_limits<ModelNodeIndex>::max)();

struct MeshJoint {
    ModelNodeIndex node = noModelNode;
    // 列向量。将绑定姿态的网格局部位置变换到此关节的绑定局部空间。
    glm::mat4 inverseBind{1.f};
};

struct MeshMorphTarget {
    std::string name;
    float defaultWeight = 0.f;
    // 增量按导入后的网格顶点索引排列，以网格局部空间表示。空数组表示该属性未提供。
    std::vector<glm::vec3> positionDeltas;
    std::vector<glm::vec3> normalDeltas;
    std::vector<glm::vec3> tangentDeltas;
};

struct MeshDeformation {
    // MeshVertex 的关节索引指向此数组。数组元素指向 ModelAsset::nodes 中的节点。
    std::vector<MeshJoint> joints;
    std::vector<MeshMorphTarget> morphTargets;
};

enum class JointWeightEncoding { Float, UNorm8, UNorm16 };

struct JointInfluence {
    std::size_t joint;
    // UNorm 分量以源整数传入，合并前不经过浮点归一化。
    float weight;
    JointWeightEncoding encoding = JointWeightEncoding::Float;
};

// 使用调用方提供的临时数组工作。写入按权重排序的前四项，同权按关节索引排序。
void packJointInfluences(MeshVertex& vertex, std::vector<JointInfluence>& influences, std::size_t jointCount);

NAMESPACE_END
