#pragma once

#include "RenderGraphPass.h"
#include <Renderer/RenderFrameOptions.h>
#include <functional>

namespace realtimerenderingengine {

// 仅保存当前图内的登记编号和独立值，不能跨帧用这些编号索引新图的资源。
struct GraphUseInfo {
    std::size_t resource;
    RenderGraphAccess access;
    bool optional;
    std::optional<std::size_t> producer;
    std::string range;
    std::string before, after; // 按子资源逐项保存导入、未定义或写入阶段编号。
    bool bound = false;
};

struct GraphPassInfo {
    std::string name;
    std::optional<std::size_t> order; // 裁剪后的调度序号，缺失时未调度。
    std::optional<double> milliseconds;
    std::vector<std::size_t> dependencies;
    std::vector<GraphUseInfo> uses;
    std::string result;
    bool executed = false;
};

struct GraphResourceInfo {
    std::string name;
    bool transient = false;
    TextureDesc texture;
    std::size_t bufferBytes = 0;
    std::optional<std::size_t> first, last; // 已调度声明的首末序号，包含运行中跳过的阶段。
};

struct GraphSnapshot {
    std::uint64_t frame = 0;
    RenderViewId view;
    std::string error;
    std::vector<GraphPassInfo> passes;
    std::vector<GraphResourceInfo> resources;
    std::optional<double> milliseconds;
};

struct GraphInspection {
    GraphSnapshot snapshot;
    // 只允许按图内唯一名称选取一个二维附件。回调在指定写入成功后、资源归还前同步借用。
    std::string attachment;
    std::function<void(const Texture2D&)> copy;
    std::optional<std::size_t> copiedResource;
    std::optional<std::size_t> copiedPass;
};

}
