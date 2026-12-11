#pragma once

#include <Base/Constants.h>
#include <RHI/Texture2D.h>
#include <array>
#include <list>
#include <memory>
#include <optional>
#include <vector>

NAMESPACE_START

class Shader;
struct FrameSubmission;

using EnvironmentHdrBytes = std::vector<unsigned char>;

struct EnvironmentHdrSource {
    std::string path;
    std::shared_ptr<const EnvironmentHdrBytes> bytes;
    bool decodeRejected = false;
};

struct IBLShaderVersion {
    std::shared_ptr<const Shader> shader;
    std::uint64_t revision = 0;

    bool operator==(const IBLShaderVersion& other) const {
        return shader == other.shader && revision == other.revision;
    }
};

struct IBLEnvironmentKey {
    std::shared_ptr<const EnvironmentHdrBytes> hdr;
    SamplerInfo sourceSampler;
    // 顺序为等距柱状转换、辐照度和镜面预滤波。各程序的积分算法和样本数由程序版本覆盖。
    std::array<TextureDesc, 3> textures;
    std::array<IBLShaderVersion, 3> programs;

    bool operator==(const IBLEnvironmentKey& other) const;
};

struct IBLBrdfKey {
    TextureDesc texture;
    IBLShaderVersion program;

    bool operator==(const IBLBrdfKey& other) const;
};

struct IBLEnvironmentMaps {
    std::shared_ptr<const Texture2D> irradiance;
    std::shared_ptr<const Texture2D> prefilter;
};

struct IBLCacheStats {
    // 烘焙数统计成功记录的候选。跨批次的命中另检查候选是否成功提交。
    std::size_t environmentBakes = 0;
    std::size_t environmentHits = 0;
    std::size_t brdfBakes = 0;
    std::size_t brdfHits = 0;
};

// AssetManager 为同一上下文持有此缓存。输出只有在本录制批次内或提交后才能复用。
class IBLCache {
public:
    IBLEnvironmentMaps findEnvironment(const IBLEnvironmentKey& key, const std::shared_ptr<const FrameSubmission>& recording);
    std::shared_ptr<const Texture2D> findBrdf(const IBLBrdfKey& key, const std::shared_ptr<const FrameSubmission>& recording);
    void storeEnvironment(IBLEnvironmentKey key, IBLEnvironmentMaps maps, std::shared_ptr<const FrameSubmission> recording);
    void storeBrdf(IBLBrdfKey key, std::shared_ptr<const Texture2D> texture, std::shared_ptr<const FrameSubmission> recording);
    IBLCacheStats stats() const { return stats_; }

private:
    struct EnvironmentEntry {
        IBLEnvironmentKey key;
        IBLEnvironmentMaps maps;
        std::shared_ptr<const FrameSubmission> submission;
    };
    struct BrdfEntry {
        IBLBrdfKey key;
        std::shared_ptr<const Texture2D> texture;
        std::shared_ptr<const FrameSubmission> submission;
    };

    std::list<EnvironmentEntry> environments_;
    std::optional<BrdfEntry> brdf_;
    IBLCacheStats stats_;
};

NAMESPACE_END
