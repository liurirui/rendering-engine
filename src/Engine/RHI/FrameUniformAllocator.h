#pragma once

#include <Base/Constants.h>
#include <cstddef>
#include <optional>

NAMESPACE_START

// 为同一帧内的上传分配字节区间。后端在旧存储可回收或被替换后重置游标。
class FrameUniformAllocator {
public:
    std::optional<std::size_t> allocate(std::size_t bytes, std::size_t alignment, std::size_t capacity) {
        if (!bytes || !alignment || used_ > capacity) return {};
        const auto remainder = used_ % alignment;
        const auto padding = remainder ? alignment - remainder : 0;
        const auto available = capacity - used_;
        if (padding > available || bytes > available - padding) return {};
        const auto offset = used_ + padding;
        used_ = offset + bytes;
        return offset;
    }

    void reset() { used_ = 0; }

private:
    std::size_t used_ = 0;
};

NAMESPACE_END
