#pragma once

#include <Assets/AssetManager.h>
#include <Assets/AssetMemory.h>
#include <RHI/MemoryStats.h>
#include <Renderer/Renderer.h>
#include <Scene/Scene.h>
#include <Scene/Mesh.h>

namespace realtimerenderingengine {

// 合并缓存、候选和场景中的版本。隐藏实例同样持有数据，实例编辑可能同时引用来源与副本。
inline AssetMemoryStats projectAssetMemory(const AssetManager& assets, const Scene& scene) {
    AssetMemorySurvey survey;
    assets.collectMemory(survey);
    for (const auto* node : scene.getMeshNodes()) {
        for (const auto& mesh : node->getMeshes()) {
            survey.add(mesh->sourceModel.get());
            survey.add(mesh->source.get());
            survey.add(mesh->geometryAsset().get());
        }
    }
    return survey.stats();
}

struct ProcessMemory {
    std::size_t workingSet = 0, privateCommit = 0;
};

struct ViewerMemorySample {
    std::uint64_t frame = 0;
    std::optional<ProcessMemory> process;
    AssetMemoryStats assets;
    DeviceMemoryStats device;
    RendererMemory renderer;
    std::uint64_t fogImages = 0; // 当前合成使用的体素纹理，含本次实际启用的历史。
};

// 只保存字节数快照，不延长场景、缓存或设备资源的寿命。
struct ViewerMemory {
    ViewerMemorySample sample;
    std::optional<ViewerMemorySample> baseline;
    double nextSample = 0.;
};

}
