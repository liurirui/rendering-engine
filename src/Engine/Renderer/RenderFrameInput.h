#pragma once

#include <Base/Bounds.h>
#include <Renderer/Billboard.h>
#include <Base/Constants.h>
#include <Base/FogMedium.h>
#include <Base/Light.h>
#include <Assets/MeshRange.h>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

NAMESPACE_START

class MeshResource;
struct MaterialAsset;
struct MaterialInstance;
struct MeshDeformationFrame;
struct MeshPrimitive;
struct MeshAsset;

// 标识在输入所属的世界内有效。宿主可以提供自己的稳定对象标识和子网格标识。
struct InstanceKey {
    std::uint64_t node = 0;
    std::uint64_t submesh = 0;

    bool operator==(const InstanceKey& other) const {
        return node == other.node && submesh == other.submesh;
    }
    bool operator<(const InstanceKey& other) const {
        return node != other.node ? node < other.node : submesh < other.submesh;
    }
};

struct RenderInstance {
    std::shared_ptr<const MeshResource> meshResource;
    std::shared_ptr<const MaterialAsset> materialAsset;
    std::shared_ptr<const MaterialInstance> materialInstance;
    glm::mat4 worldMatrix{1.0f};
    Bounds localBounds;
    bool supportsNormalMapping = false;
    bool castShadows = true;
    bool receiveShadows = true;
    std::optional<InstanceKey> key;
    std::optional<glm::mat4> previousWorldMatrix;
    // 同一实例的运动世代不同时，快照之间不匹配前姿态。
    std::uint64_t motionGeneration = 0;
    // 缺省时绘制整个网格。显式范围以索引元素计，空段不绘制，localBounds 应包住该段。
    std::optional<MeshRange> range;
    // 原地更新几何后须改变版本。直接提交的宿主也须在换段或内容变化时清空前姿态。
    std::uint64_t geometryRevision = 0;
    // 帧快照独立持有 CPU 网格与局部姿态，所有渲染阶段可读取相同结果。
    std::shared_ptr<const MeshDeformationFrame> deformation;
    // 显式前姿态来自上一成功提交，几何和网格范围必须与当前实例匹配。
    std::shared_ptr<const MeshDeformationFrame> previousDeformation;
    // Scene 入口仅为带多级误差的静态段和纯蒙皮段保留此别名。直接提交帧的宿主自行指定 range。
    std::shared_ptr<const MeshPrimitive> lodPrimitive;
    std::size_t selectedLevel = 0;
    // 可选的同版本 CPU 几何，仅用于细化刚体的近场包围盒查询。
    std::shared_ptr<const MeshAsset> geometry;
    // 刚体植被受风时，仅为降水遮挡保留摆动前的世界空间高度轴。
    std::optional<glm::vec3> shelterHeightAxis;
    // 无限远背景使用封闭、双面、不透明的刚体，局部坐标表示世界方向，不参与表面和阴影绘制。
    bool skybox = false;
};

struct RenderFogMedium {
    FogMedium medium;
    glm::mat4 worldFromLocal{1.f}; // 从标准局部盒或球到世界空间的仿射矩阵。
};

struct RenderFrameInput {
    // 提交可见实例时，GPU 资源必须属于当前渲染器的上下文。
    std::vector<RenderInstance> instances;
    // 直接调用的宿主须让光源存活到 renderFrame() 返回。通过场景提取时，由下方的所有者引用保证生命周期。
    const DirectionLight* directionalLight = nullptr;
    std::vector<const PointLight*> pointLights;
    std::string environmentHdrPath;
    // 同一世界的连续帧应使用稳定的非零键。
    // 传零会在每次调用时重新建立时域历史。
    std::uint64_t historyKey = 0;
    // 节点灯的世界空间副本随帧共享，移动或移除节点不会改写已提取的帧。
    std::shared_ptr<const LightCollection> lightLifetime;
    std::vector<const SpotLight*> spotLights;
    std::vector<RenderFogMedium> fogMedia;
    // 同一世界内发布网格编辑后递增，避免时域累积混合修改前的画面。
    std::uint64_t meshEditRevision = 0;
    std::shared_ptr<const Billboards> billboards;
};

NAMESPACE_END
