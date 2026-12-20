#pragma once

#include <Engine/Assets/AssetManager.h>
#include <Engine/Assets/AssetTypes.h>

namespace mesh_test {

// 直接提交绘制的夹具只取 GPU 几何，验证和缓存仍走 Viewer 使用的程序化网格入口。
inline std::shared_ptr<realtimerenderingengine::MeshResource> upload(
    realtimerenderingengine::AssetManager& assets, const std::string& key,
    const realtimerenderingengine::MeshAsset& geometry) {
    const auto mesh = assets.loadProceduralMesh(key, geometry);
    return mesh ? mesh->resource : nullptr;
}

} // namespace mesh_test
