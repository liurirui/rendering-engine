#pragma once

#include "AssetTypes.h"
#include <unordered_set>

namespace realtimerenderingengine {

struct AssetMemoryStats {
    std::size_t models = 0, meshes = 0;
    std::size_t geometry = 0, bvh = 0, deformation = 0, animation = 0;
    std::size_t encoded = 0, decoded = 0;
    // 上传凭据持有的显式暂存单列，不并入 CPU 合计，也不假定其驻留在设备或主存。
    std::size_t staging = 0, pendingWorkers = 0;
    std::size_t total() const { return geometry + bvh + deformation + animation + encoded + decoded; }
};

// 每次同步快照独占一个统计器。已发布资产只在设备线程读取，后台只能统计尚未移交的私有数据。
// 按实际对象地址去重，不延长资产寿命。
// 统计数组有效元素字节，忽略预留容量、容器开销、名称与材质等元数据。
class AssetMemorySurvey {
public:
    const AssetMemoryStats& stats() const { return stats_; }

    void add(const MeshAsset* mesh) {
        if (!mesh || !seen_.insert(mesh).second) return;
        ++stats_.meshes;
        // CPU 始终保留 unsigned int 索引，GPU 允许压缩为 16 位。
        stats_.geometry += bytes(mesh->vertices) + bytes(mesh->indices);
        if (mesh->bvh && seen_.insert(mesh->bvh.get()).second) stats_.bvh += mesh->bvh->storageBytes();
        const auto* shape = mesh->deformation.get();
        if (!shape || !seen_.insert(shape).second) return;
        stats_.deformation += bytes(shape->joints);
        for (const auto& morph : shape->morphTargets)
            stats_.deformation += bytes(morph.positionDeltas) + bytes(morph.normalDeltas) + bytes(morph.tangentDeltas);
    }

    void add(const ModelAsset* model) {
        if (!model || !seen_.insert(model).second) return;
        ++stats_.models;
        for (const auto& mesh : model->meshes) add(mesh.get());
        for (const auto& clip : model->animations)
            for (const auto& track : clip.tracks)
                stats_.animation += bytes(track.seconds) + bytes(track.values);
    }

    void addEncoded(const std::vector<unsigned char>* image) {
        if (image && !image->empty() && seen_.insert(image->data()).second) stats_.encoded += image->size();
    }
    void addPixels(const unsigned char* rgba, int width, int height) {
        if (rgba && seen_.insert(rgba).second) stats_.decoded += std::size_t(width) * height * 4;
    }
    void addStaging(std::size_t count) { stats_.staging += count; }
    void skipWorker() { ++stats_.pendingWorkers; }

private:
    template<class T>
    static std::size_t bytes(const std::vector<T>& data) { return data.size() * sizeof(T); }
    std::unordered_set<const void*> seen_;
    AssetMemoryStats stats_;
};

}
