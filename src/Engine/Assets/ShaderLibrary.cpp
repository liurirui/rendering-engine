#include "ShaderLibrary.h"

#include <Base/Logger.h>
#include <RHI/Shader.h>
#include <RHI/ShaderSource.h>
#include <RHI/RenderContext.h>
#include <algorithm>
#include <fstream>
#include <functional>
#include <sstream>
#include <sys/stat.h>
#include <windows.h>

NAMESPACE_START

namespace {

int passKey(ShaderPassType pass) {
    return static_cast<int>(pass);
}

const char* passName(ShaderPassType pass) {
    switch (pass) {
        case ShaderPassType::Forward: return "forward";
        case ShaderPassType::Shadow: return "shadow";
        case ShaderPassType::Debug: return "debug";
    }
    return "unknown";
}

bool readTextFile(const std::string& path, std::string& output) {
    std::ifstream file(path, std::ios::in | std::ios::binary);
    if (!file.is_open()) {
        return false;
    }
    std::ostringstream stream;
    stream << file.rdbuf();
    output = stream.str();
    return true;
}

uint64_t fileTimestamp(const std::string& path) {
    if (path.empty()) {
        return 0;
    }
    WIN32_FILE_ATTRIBUTE_DATA data {};
    if (!GetFileAttributesExA(path.c_str(), GetFileExInfoStandard, &data)) {
        return 0;
    }
    ULARGE_INTEGER timestamp;
    timestamp.HighPart = data.ftLastWriteTime.dwHighDateTime;
    timestamp.LowPart = data.ftLastWriteTime.dwLowDateTime;
    return timestamp.QuadPart;
}

std::string injectDefines(const std::string& source, const std::vector<std::string>& defines) {
    if (defines.empty()) {
        return source;
    }

    std::ostringstream block;
    for (const std::string& define : defines) {
        if (!define.empty()) {
            block << "#define " << define << "\n";
        }
    }

    const auto versionEnd = glsl_source::versionDirectiveEnd(source);
    if (versionEnd == std::string::npos) return block.str() + source;
    const auto lineBreak = source[versionEnd - 1] == '\n' || source[versionEnd - 1] == '\r' ? "" : "\n";
    return source.substr(0, versionEnd) + lineBreak + block.str() + source.substr(versionEnd);
}

void normalizeDefines(std::vector<std::string>& defines) {
    std::sort(defines.begin(), defines.end());
    defines.erase(std::unique(defines.begin(), defines.end()), defines.end());
}

} // 匿名命名空间结束

const char* ShaderLibrary::DefaultLitShaderName() { return "engine/default-lit"; }
const char* ShaderLibrary::DepthOnlyShaderName() { return "engine/depth-only"; }
const char* ShaderLibrary::LightDebugShaderName() { return "engine/light-debug"; }
const char* ShaderLibrary::ScreenShaderName() { return "engine/screen"; }
const char* ShaderLibrary::ToneMapShaderName() { return "engine/display/tone-map"; }
const char* ShaderLibrary::LuminanceClearShaderName() { return "engine/luminance/histogram-clear"; }
const char* ShaderLibrary::LuminanceHistogramShaderName() { return "engine/luminance/histogram-accumulate"; }
const char* ShaderLibrary::LuminanceReduceShaderName() { return "engine/luminance/histogram-reduce"; }
const char* ShaderLibrary::LuminanceRasterShaderName() { return "engine/luminance/raster-reduce"; }
const char* ShaderLibrary::FxaaShaderName() { return "engine/display/fxaa"; }
const char* ShaderLibrary::SmaaShaderName() { return "engine/display/smaa"; }
const char* ShaderLibrary::SceneHistoryShaderName() { return "engine/temporal/scene-history"; }
const char* ShaderLibrary::HistoryReprojectionShaderName() { return "engine/temporal/reprojection"; }
const char* ShaderLibrary::HistoryDepthTestShaderName() { return "engine/temporal/depth-test"; }
const char* ShaderLibrary::HistoryColorClipShaderName() { return "engine/temporal/color-clip"; }
const char* ShaderLibrary::TemporalResolveShaderName() { return "engine/temporal/resolve"; }
const char* ShaderLibrary::TemporalSceneColorShaderName() { return "engine/temporal/scene-color"; }
const char* ShaderLibrary::ExternalReactiveMaskShaderName() { return "engine/temporal/external-reactive-mask"; }
const char* ShaderLibrary::TemporalDebugShaderName() { return "engine/temporal/debug"; }
const char* ShaderLibrary::ForegroundMotionShaderName() { return "engine/temporal/foreground-motion"; }
const char* ShaderLibrary::PostProcessShaderName() { return "engine/post-process"; }
const char* ShaderLibrary::IBLShaderName() { return "engine/ibl"; }

void ShaderLibrary::setRootPath(std::string rootPath) {
    std::replace(rootPath.begin(), rootPath.end(), '\\', '/');
    while (!rootPath.empty() && rootPath.back() == '/') {
        rootPath.pop_back();
    }
    rootPath_ = std::move(rootPath);
    registerBuiltinTechniques();
}

void ShaderLibrary::registerBuiltinTechniques() {
    if (builtinsRegistered_) {
        return;
    }
    builtinsRegistered_ = true;

    ShaderTechniqueDesc defaultLit;
    defaultLit.name = DefaultLitShaderName();
    defaultLit.passes[passKey(ShaderPassType::Forward)] = {
        "resources/shaders/default_lit.vert", "resources/shaders/default_lit.frag", "", true, true, true };
    registerTechnique(defaultLit);

    ShaderTechniqueDesc depthOnly;
    depthOnly.name = DepthOnlyShaderName();
    depthOnly.passes[passKey(ShaderPassType::Shadow)] = {
        "resources/shaders/depth_only.vert", "resources/shaders/depth_only.frag", "" };
    registerTechnique(depthOnly);

    ShaderTechniqueDesc lightDebug;
    lightDebug.name = LightDebugShaderName();
    lightDebug.passes[passKey(ShaderPassType::Debug)] = {
        "resources/shaders/light_debug.vert", "resources/shaders/light_debug.frag", "" };
    registerTechnique(lightDebug);

    registerPass(SceneHistoryShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/scene_history.frag", ""});
    registerPass(HistoryReprojectionShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/history_reprojection.frag", ""});
    registerPass(HistoryDepthTestShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/history_depth_test.frag", ""});
    registerPass(HistoryColorClipShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/history_color_clip.frag", ""});
    registerPass(TemporalResolveShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/temporal_resolve.frag", ""});
    registerPass(TemporalSceneColorShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/temporal_scene_color.frag", ""});
    registerPass(ExternalReactiveMaskShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/temporal_external_reactive_mask.frag", ""});
    registerPass(TemporalDebugShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/temporal_debug.frag", ""});
    registerPass(ForegroundMotionShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/foreground_motion.frag", ""});
    registerPass(ToneMapShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/display_tonemap.frag", ""});
    registerComputePass(LuminanceClearShaderName(),
        {"resources/shaders/luminance_histogram_clear.comp", {{0, BufferAccess::StorageWrite}}, {}});
    registerComputePass(LuminanceHistogramShaderName(), {"resources/shaders/luminance_histogram_accumulate.comp",
        {{0, BufferAccess::StorageReadWrite}}, {{1, TextureFormat::RGBA32_Float, TextureAccess::StorageRead}}});
    registerComputePass(LuminanceReduceShaderName(), {"resources/shaders/luminance_histogram_reduce.comp",
        {{0, BufferAccess::StorageRead}}, {{1, TextureFormat::RGBA32_Float, TextureAccess::StorageWrite}}});
    registerPass(LuminanceRasterShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/luminance_raster_reduce.frag", ""});
    registerPass(FxaaShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/display_fxaa.frag", ""});
    registerPass(SmaaShaderName(), ShaderPassType::Forward,
        { "resources/shaders/fullscreen.vert", "resources/shaders/display_smaa.frag", "" });
    registerPass(ScreenShaderName(), ShaderPassType::Forward,
        {"resources/shaders/fullscreen.vert", "resources/shaders/screen_present.frag", ""});
}

void ShaderLibrary::registerTechnique(const ShaderTechniqueDesc& technique) {
    if (technique.name.empty() || technique.passes.empty()) {
        Logger::Error("Register technique rejected invalid description. name=" + technique.name);
        return;
    }
    techniques_[technique.name] = technique;
    stats_.techniqueCount = techniques_.size();
    Logger::Info("Register shader technique. name=" + technique.name +
        ", passes=" + std::to_string(technique.passes.size()));
}

void ShaderLibrary::registerPass(const std::string& techniqueName, ShaderPassType pass, const ShaderPassDesc& desc) {
    if (techniqueName.empty() || desc.vertexPath.empty() || desc.fragmentPath.empty()) {
        Logger::Error("Register shader pass rejected invalid description. technique=" + techniqueName);
        return;
    }
    ShaderTechniqueDesc& technique = techniques_[techniqueName];
    technique.name = techniqueName;
    technique.passes[passKey(pass)] = desc;
    stats_.techniqueCount = techniques_.size();
}

bool ShaderLibrary::registerComputePass(const std::string& name, ComputeShaderPassDesc desc) {
    if (name.empty() || desc.sourcePath.empty()) return false;
    auto& pass = computePasses_[name];
    pass.source = std::move(desc);
    for (auto& variant : pass.variants) variant.second.dirty = true;
    return true;
}

std::shared_ptr<const ComputePipeline> ShaderLibrary::getComputePass(const ShaderHandle& handle) {
    const auto found = computePasses_.find(handle.name);
    if (found == computePasses_.end() || !renderContext_.computeCapabilities()) return {};
    auto& pass = found->second;
    auto defines = handle.defines;
    normalizeDefines(defines);
    auto& variant = pass.variants[defines];
    const auto path = resolvePath(pass.source.sourcePath);
    if (variant.dirty || variant.attemptedPath != path) compileComputeRecord(handle.name, pass.source, defines, path, variant);
    return variant.pipeline;
}

std::shared_ptr<Shader> ShaderLibrary::get(const ShaderHandle& handle) {
    return getPass(handle, ShaderPassType::Forward);
}

std::shared_ptr<Shader> ShaderLibrary::getOrCreate(const std::string& name) {
    ShaderPassType pass = ShaderPassType::Forward;
    if (name == DepthOnlyShaderName()) pass = ShaderPassType::Shadow;
    else if (name == LightDebugShaderName()) pass = ShaderPassType::Debug;
    return getPass(ShaderHandle(name), pass);
}

std::shared_ptr<Shader> ShaderLibrary::getPass(const ShaderHandle& handle, ShaderPassType pass,
    const std::vector<std::string>& defines) {
    ShaderHandle requested = handle;
    if (!requested.isValid()) {
        requested.name = DefaultLitShaderName();
    }
    auto shader = findPass(requested, pass, defines);
    if (shader || requested.name == DefaultLitShaderName()) {
        return shader;
    }
    Logger::Warn("Shader pass unavailable. technique=" + requested.name + ", pass=" + passName(pass) +
        ", fallback=" + DefaultLitShaderName());
    requested.name = DefaultLitShaderName();
    return findPass(requested, ShaderPassType::Forward, defines);
}

std::shared_ptr<Shader> ShaderLibrary::getPassStrict(const ShaderHandle& handle, ShaderPassType pass,
    const std::vector<std::string>& defines) {
    return handle.isValid() ? findPass(handle, pass, defines) : nullptr;
}

std::shared_ptr<Shader> ShaderLibrary::getRigidVelocityVariant(const ShaderHandle& forward) {
    return getSurfaceVariant(forward, SurfaceShaderVariant::RigidVelocity);
}

std::shared_ptr<Shader> ShaderLibrary::getSurfaceVariant(const ShaderHandle& forward, SurfaceShaderVariant requested, bool* carriesPreviousDepth) {
    if (carriesPreviousDepth) *carriesPreviousDepth = false;
    const bool motion = requested == SurfaceShaderVariant::RigidVelocity;
    const auto supports = [motion](const ShaderPassDesc& source) {
        return motion ? source.supportsRigidVelocity : source.supportsNormalRoughness;
    };
    const auto pass = ShaderPassType::Forward;
    if (!getPassStrict(forward, pass)) return nullptr;
    const auto& base = programs_.at(buildProgramKey(forward.name, pass, forward.defines));
    if (!supports(base.source)) return nullptr;

    auto handle = forward;
    handle.defines.emplace_back(motion ? "ENGINE_RIGID_VELOCITY" : "ENGINE_NORMAL_ROUGHNESS");
    auto shader = getPassStrict(handle, pass);
    if (!shader) return nullptr;
    const auto& variant = programs_.at(buildProgramKey(handle.name, pass, handle.defines));
    if (!supports(variant.source) || base.compiledSources != variant.compiledSources) return nullptr;
    if (carriesPreviousDepth) *carriesPreviousDepth = motion && base.source.supportsPreviousViewDepth && variant.source.supportsPreviousViewDepth;
    return shader;
}

std::shared_ptr<Shader> ShaderLibrary::findPass(const ShaderHandle& handle, ShaderPassType pass,
    const std::vector<std::string>& defines) {
    std::vector<std::string> resolvedDefines = handle.defines;
    resolvedDefines.insert(resolvedDefines.end(), defines.begin(), defines.end());
    normalizeDefines(resolvedDefines);
    const std::string& techniqueName = handle.name;
    const std::string key = buildProgramKey(techniqueName, pass, resolvedDefines);
    auto existing = programs_.find(key);
    if (existing != programs_.end()) {
        return existing->second.shader->isValid() ? existing->second.shader : nullptr;
    }

    return createProgram(techniqueName, pass, resolvedDefines);
}

std::shared_ptr<Shader> ShaderLibrary::createProgram(const std::string& techniqueName, ShaderPassType pass,
    const std::vector<std::string>& defines) {
    auto techniqueIt = techniques_.find(techniqueName);
    if (techniqueIt == techniques_.end()) {
        Logger::Error("Unknown shader technique. name=" + techniqueName);
        return nullptr;
    }
    auto passIt = techniqueIt->second.passes.find(passKey(pass));
    if (passIt == techniqueIt->second.passes.end()) {
        Logger::Error("Technique has no requested pass. name=" + techniqueName + ", pass=" + passName(pass));
        return nullptr;
    }

    ProgramRecord record;
    record.key = buildProgramKey(techniqueName, pass, defines);
    record.techniqueName = techniqueName;
    record.pass = pass;
    record.source = passIt->second;
    record.defines = defines;
    record.shader = renderContext_.createShader(record.key);
    if (!record.shader) return nullptr;
    const bool valid = compileRecord(record, false);
    const std::string key = record.key;
    const auto& stored = programs_.emplace(key, std::move(record)).first->second;
    return valid ? stored.shader : nullptr;
}

bool ShaderLibrary::compileRecord(ProgramRecord& record, bool isReload) {
    updateRecordTimestamps(record);
    const bool hadProgram = record.shader->isValid();
    const std::string vertexPath = resolvePath(record.source.vertexPath);
    const std::string fragmentPath = resolvePath(record.source.fragmentPath);
    const std::string geometryPath = resolvePath(record.source.geometryPath);
    std::string vertexSource, fragmentSource, geometrySource;
    if (!readTextFile(vertexPath, vertexSource) || !readTextFile(fragmentPath, fragmentSource) ||
        (!geometryPath.empty() && !readTextFile(geometryPath, geometrySource))) {
        Logger::Error("Shader source load failed. name=" + record.key + ", vertex=" + vertexPath +
            ", fragment=" + fragmentPath + ", geometry=" + geometryPath);
        if (isReload) {
            ++stats_.failedReloads;
        }
        return false;
    }

    std::array<std::size_t, 3> sources{};
    if (record.source.supportsRigidVelocity || record.source.supportsNormalRoughness) {
        const std::hash<std::string> hash;
        sources = {hash(vertexSource), hash(fragmentSource), hash(geometrySource)};
    }
    vertexSource = injectDefines(vertexSource, record.defines);
    fragmentSource = injectDefines(fragmentSource, record.defines);
    if (!geometrySource.empty()) geometrySource = injectDefines(geometrySource, record.defines);

    const bool success = record.shader->compileAndReplace(vertexSource.c_str(), fragmentSource.c_str(),
        geometrySource.empty() ? nullptr : geometrySource.c_str());
    if (!success) {
        if (isReload) {
            ++stats_.failedReloads;
        }
        Logger::Error(std::string(hadProgram ? "Shader reload rejected; previous program remains active. name=" :
            "Shader program unavailable. name=") + record.key);
        return false;
    }

    record.compiledSources = sources;
    if (!hadProgram) {
        ++stats_.programCount;
        if (!record.defines.empty()) ++stats_.variantCount;
    }
    if (isReload) {
        ++stats_.successfulReloads;
        Logger::Info("Shader hot reload succeeded. name=" + record.key);
    }
    else {
        Logger::Info("Shader program ready. name=" + record.key + ", vertex=" + vertexPath +
            ", fragment=" + fragmentPath);
    }
    return true;
}

void ShaderLibrary::compileComputeRecord(const std::string& name, const ComputeShaderPassDesc& desc,
    const std::vector<std::string>& defines, const std::string& path, ComputeProgramRecord& record) {
    // 保存本次尝试的文件状态。失败时继续使用旧快照，等文件变化或手动刷新后再试。
    record.attemptedPath = path;
    record.timestamp = fileTimestamp(path);
    record.dirty = false;

    std::string source;
    if (!readTextFile(path, source)) {
        Logger::Error("Compute shader source load failed. name=" + name + ", path=" + path);
        return;
    }
    auto candidate = renderContext_.createComputePipeline({name, injectDefines(source, defines), desc.storageBuffers, desc.storageImages});
    if (!candidate) {
        Logger::Error(std::string(record.pipeline ? "Compute shader reload rejected; previous pipeline remains active. name=" :
            "Compute shader pipeline unavailable. name=") + name + ", path=" + path);
        return;
    }
    record.pipeline = std::move(candidate);
}

std::shared_ptr<Shader> ShaderLibrary::registerShader(const std::string& name, const char* vertexCode,
    const char* fragmentCode, const char* geometryCode) {
    std::shared_ptr<Shader> shader(renderContext_.createShader(name));
    if (!shader || !shader->compileAndReplace(vertexCode, fragmentCode, geometryCode)) return nullptr;
    ProgramRecord record;
    record.key = name;
    record.techniqueName = name;
    record.shader = shader;
    const auto existing = programs_.find(name);
    if (existing == programs_.end() || !existing->second.shader->isValid()) ++stats_.programCount;
    else if (!existing->second.defines.empty()) --stats_.variantCount;
    programs_[name] = std::move(record);
    return shader;
}

void ShaderLibrary::updateHotReload(bool force) {
    force = force || reloadRequested_;
    reloadRequested_ = false;
    const auto now = std::chrono::steady_clock::now();
    if (!force && lastHotReloadCheck_.time_since_epoch().count() != 0 &&
        std::chrono::duration_cast<std::chrono::milliseconds>(now - lastHotReloadCheck_).count() < 500) {
        return;
    }
    lastHotReloadCheck_ = now;

    for (auto& pair : programs_) {
        ProgramRecord& record = pair.second;
        if (record.source.vertexPath.empty() || record.source.fragmentPath.empty()) continue;
        const uint64_t vertexTime = fileTimestamp(resolvePath(record.source.vertexPath));
        const uint64_t fragmentTime = fileTimestamp(resolvePath(record.source.fragmentPath));
        const uint64_t geometryTime = fileTimestamp(resolvePath(record.source.geometryPath));
        if (force || vertexTime != record.vertexTimestamp || fragmentTime != record.fragmentTimestamp ||
            geometryTime != record.geometryTimestamp) {
            compileRecord(record, true);
        }
    }

    if (computePasses_.empty() || !renderContext_.computeCapabilities()) return;
    for (auto& [name, pass] : computePasses_) {
        const auto path = resolvePath(pass.source.sourcePath);
        const auto timestamp = fileTimestamp(path);
        for (auto& [defines, variant] : pass.variants) {
            if (force || variant.dirty || variant.attemptedPath != path || variant.timestamp != timestamp) {
                compileComputeRecord(name, pass.source, defines, path, variant);
            }
        }
    }
}

ShaderLibraryStats ShaderLibrary::getStats() const {
    ShaderLibraryStats result = stats_;
    result.techniqueCount = techniques_.size();
    return result;
}

void ShaderLibrary::updateRecordTimestamps(ProgramRecord& record) const {
    record.vertexTimestamp = fileTimestamp(resolvePath(record.source.vertexPath));
    record.fragmentTimestamp = fileTimestamp(resolvePath(record.source.fragmentPath));
    record.geometryTimestamp = fileTimestamp(resolvePath(record.source.geometryPath));
}

std::string ShaderLibrary::resolvePath(const std::string& path) const {
    if (path.empty()) return "";
    std::string normalized = path;
    std::replace(normalized.begin(), normalized.end(), '\\', '/');
    if (normalized.size() > 1 && normalized[1] == ':') return normalized;
    return rootPath_.empty() ? normalized : rootPath_ + "/" + normalized;
}

std::string ShaderLibrary::buildProgramKey(const std::string& techniqueName, ShaderPassType pass,
    std::vector<std::string> defines) {
    normalizeDefines(defines);
    std::string key = techniqueName + "#" + passName(pass);
    for (const std::string& define : defines) key += "+" + define;
    return key;
}

NAMESPACE_END
