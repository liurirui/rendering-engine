#pragma once

#include "MaterialEditing.h"
#include <Assets/AssetManager.h>

NAMESPACE_START

// 每个宿主文档一个换图会话，独占队列的单图入口。设备线程在场景提交前轮询。
// 从打开选择器到上传结束始终使用原始目标，期间切换选择不会重定向编辑。
class MaterialTextures {
public:
    MaterialTextures(AssetManager& assets, ModelLoadQueue& queue) : assets_(assets), queue_(queue) {}
    MaterialTextures(const MaterialTextures&) = delete;
    MaterialTextures& operator=(const MaterialTextures&) = delete;

    bool choose(Scene& scene, const MaterialTarget& target, std::string_view id, bool orm = false);
    bool select(Scene& scene, std::string path);
    bool resample(Scene& scene, const MaterialTarget& target, std::string_view id, SamplerInfo sampler);
    bool poll(Scene& scene, EditHistory& history);
    void cancel();
    bool busy() const { return request_.has_value(); }
    bool choosing() const { return busy() && !request_->ticket; }
    const std::string& status() const { return status_; }

private:
    struct Slot {
        const MaterialParameter* parameter;
        MaterialTexture previous;
        bool overridden;
    };
    struct Pending {
        MaterialTarget target;
        std::uint64_t bindingRevision;
        std::vector<Slot> slots;
        std::uint64_t ticket = 0;
    };
    bool current(Scene& scene) const;
    bool start(TextureSource source, SamplerInfo sampler);
    bool finish(const char* status);

    AssetManager& assets_;
    ModelLoadQueue& queue_;
    std::optional<Pending> request_;
    std::string status_;
};

NAMESPACE_END
