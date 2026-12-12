#pragma once

#include <Base/Constants.h>
#include <cstddef>
#include <cstdint>

NAMESPACE_START

// 索引以元素为单位。范围只能从完整三角形的边界开始，空段合法但不参与绘制和拾取。
struct MeshRange {
    std::uint32_t firstIndex = 0;
    std::uint32_t indexCount = 0;

    bool valid(std::size_t total) const {
        return firstIndex % 3 == 0 && indexCount % 3 == 0 &&
            firstIndex <= total && indexCount <= total - firstIndex;
    }
    bool operator==(const MeshRange& other) const {
        return firstIndex == other.firstIndex && indexCount == other.indexCount;
    }
    bool operator!=(const MeshRange& other) const { return !(*this == other); }
};

NAMESPACE_END
