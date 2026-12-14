#pragma once

#include <Base/Constants.h>
#include <cstdint>
#include <memory>
#include <vector>

NAMESPACE_START

class Scene;

// 命令在宿主线程串行执行。失败必须保持目标不变，不得重入历史。
struct EditCommand {
    virtual ~EditCommand() = default;
    virtual bool apply(Scene& scene) = 0;
    virtual bool revert(Scene& scene) = 0;
    // 后一条已执行成功。同一次手势的连续编辑可合并，只保留第一次的旧状态。
    virtual bool absorb(EditCommand& next) noexcept { return false; }
};

// 由应用文档持有。历史可能保留贴图，关闭项目时须在设备销毁之前清空。
class EditHistory {
public:
    bool previewing() const { return previewing_; }
    bool execute(Scene& scene, std::unique_ptr<EditCommand> command) {
        if (previewing_) return false;
        // 在执行之前保证有空间记录命令，失败仍可重做原分支。
        if (entries_.capacity() < limit_ + 1) entries_.reserve(limit_ + 1);
        if (!command || !command->apply(scene)) return false;
        const auto state = ++latestState_;
        // 保存点必须可撤销回到当时的值，连续手势在此开始新的命令。
        if (cursor_ && !canRedo() && !atSavePoint() && entries_.back().command->absorb(*command)) {
            entries_.back().state = state;
            return true;
        }
        entries_.resize(cursor_);
        entries_.push_back({std::move(command), state});
        if (entries_.size() > limit_) {
            firstState_ = entries_.front().state;
            entries_.erase(entries_.begin());
        }
        cursor_ = entries_.size();
        return true;
    }
    bool undo(Scene& scene) {
        if (previewing_ || !canUndo() || !entries_[cursor_ - 1].command->revert(scene)) return false;
        --cursor_;
        return true;
    }
    bool redo(Scene& scene) {
        if (previewing_ || !canRedo() || !entries_[cursor_].command->apply(scene)) return false;
        ++cursor_;
        return true;
    }
    bool canUndo() const { return cursor_ != 0; }
    bool canRedo() const { return cursor_ < entries_.size(); }
    bool atSavePoint() const { return currentState() == savedState_; }
    void markSaved() { if (!previewing_) savedState_ = currentState(); }
    void clear() {
        if (previewing_) return;
        firstState_ = currentState();
        entries_.clear();
        cursor_ = 0;
    }

private:
    // 预览独占文档写入，历史游标和既有分支仍可查询。持有者先恢复原值并归还，再提交命令。
    friend class ProjectLighting;
    friend class ProjectEffects;
    friend class PlaybackPreview;
    friend class ProjectTransforms;
    friend class MaterialPreview;
    bool beginPreview() {
        if (previewing_) return false;
        previewing_ = true;
        return true;
    }
    void endPreview() { previewing_ = false; }
    bool previewing_ = false;
    struct Entry {
        std::unique_ptr<EditCommand> command;
        std::uint64_t state;
    };
    std::uint64_t currentState() const { return cursor_ ? entries_[cursor_ - 1].state : firstState_; }

    static constexpr std::size_t limit_ = 256;
    std::vector<Entry> entries_;
    std::size_t cursor_ = 0;
    // 淘汰历史时，首条剩余命令仍可撤销到这一状态。
    std::uint64_t firstState_ = 0;
    std::uint64_t savedState_ = 0;
    std::uint64_t latestState_ = 0;
};

NAMESPACE_END
