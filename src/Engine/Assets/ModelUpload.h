#pragma once

#include "AssetManager.h"
#include "ModelImporter.h"
#include "ModelLoadQueue.h"
#include <RHI/RenderContext.h>
#include <chrono>
#include <limits>

NAMESPACE_START

// 候选始终由设备线程持有。同步入口省略帧限额，异步入口最多保留一个未完成的纹理提交。
struct AssetManager::Upload {
    ModelImport imported;
    std::uint64_t revision;
    TextureCache pendingTextures;
    std::size_t binding = 0;
    std::size_t meshIndex = 0;
    std::unique_ptr<TextureUpload> transfer;
    std::shared_ptr<ModelAsset> published;

    std::exception_ptr failure;
    bool retire(AssetManager& assets, UploadFrame& stats, bool closing);
    // 返回真表示已结束。只有 published 非空时才完成缓存切换。
    bool advance(AssetManager& assets, UploadFrame* stats = nullptr, UploadBudget budget = {},
        std::chrono::steady_clock::time_point start = {},
        std::size_t stagingLimit = (std::numeric_limits<std::size_t>::max)());
};

NAMESPACE_END
