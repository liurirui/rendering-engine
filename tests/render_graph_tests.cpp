#include <Renderer/FrameColorCandidates.h>
#include <Renderer/DynamicResolution.h>
#include <Renderer/RenderQueue.h>
#include <Renderer/RenderQueueBuilder.h>
#include <Assets/MaterialSchema.h>
#include <Assets/MeshResource.h>
#include <Renderer/Shadow/DirectionalShadow.h>
#include <Renderer/RenderFrameOptions.h>
#include <Renderer/SceneSampling.h>
#include <RHI/Shader.h>
#include <RHI/ShaderLayout.h>
#include <RHI/FrameUniformAllocator.h>
#include <Scene/Scene.h>
#include <Base/Camera.h>
#include <Base/Light.h>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <tuple>
#include <vector>
#include "volume_profile_cpu_fixture.h"

#include <Renderer/RenderGraph/GraphProfiler.h>

namespace {
using namespace realtimerenderingengine;
using Result = RenderGraphPassResult;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void verifyDirectionalShadowFit() {
    Camera camera;
    DirectionalShadowSettings settings;
    settings.width = 512;
    settings.height = 256;
    settings.maxDistance = 16.f;
    const glm::vec3 direction(0, 0, -1);
    const glm::vec4 receiver(0, 0, -5, 1);
    RenderQueue queue;
    const auto fit = [&] { return planDirectionalShadows(camera.getView(4.f / 3.f), direction, settings, queue).single; };
    const auto initial = fit();
    require(initial.has_value(), "could not fit a directional shadow view");
    // 从光空间投影的 X 比例反求每个纹素的世界宽度，然后分别平移四分之一和四分之三纹素。
    const float texel = 2.f / (settings.width * (*initial)[0][0]);
    camera.setPosition({texel * .25f, 0, 0});
    const auto insideCell = fit();
    require(insideCell && std::abs(((*insideCell - *initial) * receiver).x) < 1e-6f,
        "subtexel movement shifted the directional projection grid");
    camera.setPosition({texel * .75f, 0, 0});
    const auto nextCell = fit();
    require(nextCell && std::abs(((*initial - *nextCell) * receiver).x - 2.f / settings.width) < 1e-6f,
        "crossing a grid cell did not advance one shadow texel");
    camera.setPosition({0, 0, 0});

    // 投影体位于相机后方，但沿光线能遮挡接收面。
    queue.shadowOrder.push_back(queue.items.size());
    queue.items.emplace_back().worldBounds = {{-1, -1, 9}, {1, 1, 11}};
    const auto extended = fit();
    const glm::vec4 blocker(0, 0, 11, 1);
    require(extended && (*initial * blocker).z < -1.f && std::abs((*extended * blocker).z) <= 1.f,
        "directional depth fit lost a caster behind the camera");
    queue.shadowOrder.push_back(queue.items.size());
    queue.items.emplace_back().worldBounds = {{999, -1, 99}, {1001, 1, 101}};
    require(fit() == extended, "an unrelated caster expanded directional depth");
    for (const unsigned int count : {3u, 4u}) {
        settings.cascadeCount = count;
        const auto plan = planDirectionalShadows(camera.getView(4.f / 3.f), direction, settings, queue);
        require(plan.single == extended, "cascade planning changed the single shadow fallback");
        const auto& cascades = plan.cascades;
        require(cascades && cascades->count == count && cascades->views[count - 1].endDistance == 16.f,
            "directional cascades did not cover the requested view range");
        float previous = Camera::nearPlane;
        for (unsigned int index = 0; index + 1 < count; ++index) {
            const auto& current = cascades->views[index];
            const float fraction = float(index + 1) / float(count);
            // 首版均匀和对数分割各占一半。混合区中点须同时落在相邻两张图内。
            const float expected = .5f * (glm::mix(Camera::nearPlane, 16.f, fraction) +
                Camera::nearPlane * std::pow(16.f / Camera::nearPlane, fraction));
            require(std::abs(expected - current.endDistance) < 1e-5f && current.blendStartDistance > previous &&
                current.blendStartDistance < current.endDistance, "directional cascade splits or overlap are invalid");
            const glm::vec4 seam(0, 0, -.5f * (current.blendStartDistance + current.endDistance), 1);
            const auto clipA = current.clipFromWorld * seam;
            const auto clipB = cascades->views[index + 1].clipFromWorld * seam;
            require(glm::all(glm::lessThanEqual(glm::abs(glm::vec3(clipA)), glm::vec3(1))) &&
                glm::all(glm::lessThanEqual(glm::abs(glm::vec3(clipB)), glm::vec3(1))),
                "the cascade overlap was not covered by both projections");
            previous = current.endDistance;
        }
        // 未知范围的投影体应为每个分区单独预留纵深，XY 纹素网格不受影响。
        queue.shadowOrder.push_back(queue.items.size());
        queue.items.emplace_back();
        const auto padded = planDirectionalShadows(camera.getView(4.f / 3.f), direction, settings, queue);
        queue.shadowOrder.pop_back();
        queue.items.pop_back();
        require(padded.single && padded.cascades && padded.cascades->count == count &&
            std::abs((*padded.single)[2][2]) < std::abs((*plan.single)[2][2]), "unknown caster lost single-view padding");
        for (unsigned int index = 0; index < count; ++index) {
            const auto& before = cascades->views[index].clipFromWorld;
            const auto& after = padded.cascades->views[index].clipFromWorld;
            require(before[0] == after[0] && before[1] == after[1] &&
                std::abs(after[2][2]) < std::abs(before[2][2]), "unknown caster changed cascade fit incorrectly");
        }
    }
    settings.maxDistance = std::numeric_limits<float>::quiet_NaN();
    require(!fit(), "directional fit accepted a non-finite view range");
    // Y 轴较粗，每纹素覆盖 2 个世界单位。投影深度跨度 10，比较偏置的一纹素等于 0.2。
    const auto rectangular = glm::orthoRH_NO(-2.f, 2.f, -3.f, 3.f, 0.f, 10.f);
    require(std::abs(directionalShadowDepthPerTexel(rectangular, 4, 3) - .2f) < 1e-6f,
        "directional bias did not use the coarser world texel and normalized depth");
    std::cout << "Directional shadow grid: 0.25 texel held, 0.75 advanced one texel; offscreen depth included\n";
}

void verifySceneSampling() {
    using Reason = SceneSampleFallback;
    RenderFrameOptions options;
    options.sceneSamples = 4;
    options.exportNormalRoughness = options.exportDepthHierarchy = options.screenSpaceReflection.exportTrace = true;
    SceneDepthNeeds needs;
    const auto ordinary = planSceneSampling(options, needs, true);
    require(ordinary.constraint == Reason::None && ordinary.resolve(true, false) == SceneResolve::AfterScene,
        "diagnostics changed MSAA coverage");
    require(ordinary.resolve(true, true) == SceneResolve::AfterOpaque &&
        planSceneSampling(options, needs, false).resolve(true, true) == SceneResolve::AfterScene,
        "transparent background ignored depth resolve support");

    // 分别覆盖可解析、缺少能力、实际附件退回单采样三种情况。
    const auto checkDepth = [&](Reason expected) {
        const auto supported = planSceneSampling(options, needs, true);
        require(supported.constraint == Reason::None && supported.resolve(true, false) == SceneResolve::AfterOpaque &&
            supported.resolve(false, false) == SceneResolve::None, "invalid resolve after target selection");
        require(planSceneSampling(options, needs, false).constraint == expected, "incorrect MSAA fallback priority");
    };
    needs.billboards = true;
    checkDepth(Reason::Billboards);
    options.effect = PostProcessEffect::ShutterBlur;
    checkDepth(Reason::ShutterBlur);
    options.jitterPixels.x = .25f;
    checkDepth(Reason::Billboards);
    options.depthOfField.enabled = true;
    options.depthOfField.maxRadiusPixels = 6.f;
    checkDepth(Reason::DepthOfField);
    needs.reflections = true;
    checkDepth(Reason::Reflection);
    needs.ambientOcclusion = true;
    checkDepth(Reason::AmbientOcclusion);
    needs.fog = true;
    checkDepth(Reason::Fog);
    options.upscaler = UpscalerMode::Taau;
    require(planSceneSampling(options, needs, false).constraint == Reason::NativeTaa, "temporal must use one sample");
    options.ssaa.scale = SsaaScale::Double;
    require(planSceneSampling(options, needs, true).constraint == Reason::Ssaa, "SSAA must use one sample");
    options.sceneSamples = 3;
    require(planSceneSampling(options, needs, true).constraint == Reason::InvalidRequest, "invalid sample count masked");
    options.sceneSamples = 1;
    require(planSceneSampling(options, needs, false).constraint == Reason::None, "explicit 1x reported fallback");
}

void verifyDynamicResolutionPolicy() {
    DynamicResolutionController controller;
    RenderFrameOptions options;
    options.dynamicResolution = {true, .875f, 10.f};
    controller.configure(options, {97, 61});
    const auto push = [&](int count, double time) {
        for (int sample = 0; sample < count; ++sample) controller.observe(controller.timingTag(), time);
    };

    const auto initialTag = controller.timingTag();
    push(7, 12.0);
    require(controller.targetScale() == 1.f, "dynamic resolution moved before the timing window filled");
    push(1, 12.0);
    require(controller.targetScale() == .9375f && controller.timingTag() != initialTag,
        "dynamic resolution did not lower its first over-budget scale");
    controller.observe(initialTag, 200.0);
    controller.observe(controller.timingTag(), std::numeric_limits<double>::quiet_NaN());
    require(!controller.status(true).meanGpuMs, "stale or invalid GPU timing entered the window");

    push(12, 5.0);
    require(controller.targetScale() == .9375f, "dynamic resolution changed during cooldown");
    push(1, 5.0);
    require(controller.targetScale() == 1.f, "dynamic resolution did not recover after cooldown");
    push(20, 9.75);
    require(controller.targetScale() == 1.f && controller.status(true).meanGpuMs == 9.75,
        "measurements inside the hysteresis band moved the scale");
    // 旧窗口有 8 个 9.75 ms，两个 13 ms 替换后仍低于 10.8 ms 上限。
    push(2, 13.0);
    require(controller.targetScale() == 1.f && controller.status(true).meanGpuMs == 10.5625,
        "timing window did not slide one sample at a time");
    push(1, 13.0);
    require(controller.targetScale() == .9375f, "sliding window did not detect the budget crossing");

    const auto beforeResize = controller.timingTag();
    controller.configure(options, {101, 67});
    require(controller.targetScale() == .9375f && controller.timingTag() != beforeResize && !controller.status(true).meanGpuMs,
        "display resize did not retain the scale and discard measurements for the old extent");
    push(32, 13.0);
    require(controller.targetScale() == .875f, "dynamic resolution crossed the minimum scale");
    options.dynamicResolution.enabled = false;
    options.renderScale = .67f;
    controller.configure(options, {101, 67});
    push(30, 100.0);
    require(controller.targetScale() == .67f && !controller.status(true).meanGpuMs,
        "disabled dynamic resolution changed the fixed scale");
}

void verifyFrameUniformAlignment() {
    FrameUniformAllocator allocator;
    require(allocator.allocate(7, 16, 64) == 0 && allocator.allocate(11, 16, 64) == 16,
        "uniform offsets do not observe the native alignment");
    require(!allocator.allocate(33, 16, 64) && allocator.allocate(16, 16, 64) == 32 &&
        allocator.allocate(16, 16, 64) == 48 && !allocator.allocate(1, 16, 64),
        "failed or exact-capacity uniform allocation corrupted the remaining range");
    allocator.reset();
    require(allocator.allocate(5, 16, 64) == 0, "uniform allocator did not start a new frame at zero");
}

void verifyGraphicsResourceBudget() {
    const auto fragment = shaderStageMask(GraphicsShaderStage::Fragment);
    const auto vertex = shaderStageMask(GraphicsShaderStage::Vertex);
    ShaderProgramLayout layout;
    layout.blocks = {{"View", ShaderParameterScope::View, GraphicsShaderStages(fragment | vertex), 0, 64},
        {"Draw", ShaderParameterScope::Draw, vertex, 1, 64},
        {"Material", ShaderParameterScope::Material, fragment, 2, 16}};
    layout.samplers = {{"materialMap", TextureKind::TwoD, fragment, {3}}, {"environment", TextureKind::Cube, fragment, {4}}};
    layout.fragmentStorageBuffers = {{"LocalLights", 0, 16}, {"ClusterSpans", 1, 16}};
    // 片元的两种缓冲及采样器各两个。资源本身恰好可用，任意颜色附件都会增加片元开销。
    require(validVulkanStageResources(layout, GraphicsShaderStage::Fragment, 6) &&
        !validVulkanStageResources(layout, GraphicsShaderStage::Fragment, 6, 1) &&
        validVulkanStageResources(layout, GraphicsShaderStage::Fragment, 8, 2) &&
        !validVulkanStageResources(layout, GraphicsShaderStage::Fragment, 7, 2) &&
        validVulkanStageResources(layout, GraphicsShaderStage::Vertex, 2, 2),
        "mixed graphics resources or framebuffer attachments were charged to the wrong Vulkan stage");
}

void verifyBoundsAndFrustum() {
    const Bounds local{{-3.f, -1.f, 2.f}, {1.f, 5.f, 3.f}};
    const auto translated = glm::translate(glm::mat4(1.f), glm::vec3(5.f, -2.f, 8.f));
    const auto rotated = glm::rotate(translated, glm::radians(37.f), glm::normalize(glm::vec3(1.f, 2.f, 3.f)));
    const auto world = glm::scale(rotated, glm::vec3(-2.f, .5f, 3.f));
    // 逐一变换八个角点取各轴极值，独立验证中心和半径算法对镜像及非均匀缩放的处理。
    Bounds reference;
    for (int corner = 0; corner < 8; ++corner) {
        const glm::vec4 point(corner & 1 ? local.max.x : local.min.x,
            corner & 2 ? local.max.y : local.min.y, corner & 4 ? local.max.z : local.min.z, 1.f);
        reference.encapsulate(glm::vec3(world * point));
    }
    const auto actual = local.transformed(world);
    require(glm::length(actual.min - reference.min) < 1e-5f && glm::length(actual.max - reference.max) < 1e-5f,
        "mirrored rotated bounds disagree with eight transformed corners");

    // 视野在 z=-2 处覆盖 x=[-4,4]、y=[-2,2]。跨过右侧面的盒中心在外，仍有部分可见。
    const Frustum frustum(glm::perspectiveRH_NO(glm::radians(90.f), 2.f, 1.f, 10.f));
    require(frustum.intersects({{4.f, -1.f, -2.2f}, {6.f, 1.f, -2.f}}) &&
        frustum.intersects({{-.1f, -.1f, -1.2f}, {.1f, .1f, -.8f}}),
        "frustum discarded a box crossing the right or near plane");
    require(!frustum.intersects({{4.5f, -1.f, -2.2f}, {6.f, 1.f, -2.f}}) &&
        !frustum.intersects({{-1.f, -3.f, -2.2f}, {1.f, -2.5f, -2.f}}) &&
        !frustum.intersects({{-1.f, -1.f, -12.f}, {1.f, 1.f, -11.f}}),
        "frustum retained a box beyond the right, bottom or far plane");
}

void verifyWorldTransformUpdates() {
    Scene scene("dirty transforms");
    const auto add = [&](SceneNode* parent) {
        auto node = std::make_unique<SceneNode>();
        auto* result = node.get();
        require(scene.attach(std::move(node), parent), "could not attach transform fixture");
        return result;
    };
    auto* branch = add(nullptr);
    auto* middle = add(branch);
    auto* leaf = add(middle);
    auto* sibling = add(nullptr);
    require(scene.updateWorldTransforms() == 5 && scene.updateWorldTransforms() == 0,
        "unchanged world matrices were recomputed");

    branch->setVisible(false);
    branch->getTransform().setLocalPosition({10, 0, 0});
    require(scene.updateWorldTransforms() == 3 && leaf->getTransform().worldMatrix()[3].x == 10.f,
        "parent edit missed a hidden descendant or dirtied an unrelated branch");
    auto& pose = leaf->getTransform();
    pose.setLocalPosition({1, 0, 0});
    require(scene.updateWorldTransforms() == 1, "leaf translation did not stay local");
    pose.setLocalRotation({90, 90, 90});
    require(scene.updateWorldTransforms() == 1, "rotation edit did not dirty the leaf");
    pose.setLocalScale({2, 3, 4});
    require(scene.updateWorldTransforms() == 1, "scale edit did not dirty the leaf");
    pose.SetSourceLocalMatrix(glm::translate(glm::mat4(1.f), glm::vec3(1, 2, 3)));
    require(scene.updateWorldTransforms() == 1 &&
        glm::length(glm::vec3(pose.worldMatrix()[3]) - glm::vec3(17, 6, -4)) < 1e-4f,
        "composed world transform lost parent, TRS order or source matrix");

    require(scene.reparent(middle, sibling) && scene.updateWorldTransforms() == 2 &&
        std::abs(pose.worldMatrix()[3].x - 7.f) < 1e-4f, "reparent did not refresh the clean subtree");
    auto detached = scene.detach(middle);
    require(scene.attach(std::move(detached), branch) && scene.updateWorldTransforms() == 2 &&
        std::abs(pose.worldMatrix()[3].x - 17.f) < 1e-4f, "reattach reused the old parent matrix");
    pose = sibling->getTransform();
    require(scene.updateWorldTransforms() == 1 && pose.worldMatrix()[3].x == 10.f,
        "assigning a clean pose lost the destination's parent");
}

void verifyPostProcessPresets() {
    using Effect = PostProcessEffect;
    RenderFrameOptions options;
    require(!options.bloom.enabled, "Bloom should default to off");
    for (Effect lens : {Effect::None, Effect::RadialBlur, Effect::Afterimage, Effect::Ripple, Effect::ShutterBlur}) {
        options.effect = lens;
        for (bool bloom : {false, true}) {
            options.bloom.enabled = bloom;
            for (float intensity : {0.f, 2.f}) {
                options.bloom.intensity = intensity;
                const auto stages = resolvePostProcess(options);
                require(stages.lensEffect == lens && stages.bloomIntensity == (bloom ? intensity : 0.f),
                    "lens selection and Bloom must be independent");
            }
        }
    }
    options.bloom.enabled = true;
    for (float intensity : {-1.0f, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()}) {
        options.bloom.intensity = intensity;
        const auto stages = resolvePostProcess(options);
        require(stages.bloomIntensity == 0.0f, "invalid Bloom intensity scheduled a stage");
    }
    require(!resolvePostProcess(options).sceneHighlights, "emissive Bloom unexpectedly selected luminance extraction");
    options.bloom.source = BloomSource::SceneHighlights;
    options.bloom.highlights = {-1.0f, 2.0f};
    require(resolvePostProcess(options).sceneHighlights == BloomHighlights{0, 0}, "invalid Bloom knee exceeds threshold");
    options.bloom.highlights = {std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()};
    require(resolvePostProcess(options).sceneHighlights == BloomHighlights{}, "invalid Bloom highlights did not restore defaults");
}

class TestTexture final : public Texture2D {
public:
    explicit TestTexture(TextureUsage usage, TextureKind kind = TextureKind::TwoD)
        : Texture2D(makeDesc(usage, kind)) {}

private:
    static TextureDesc makeDesc(TextureUsage usage, TextureKind kind) {
        TextureDesc desc;
        desc.width = desc.height = 8;
        desc.usage = usage;
        if (hasUsage(usage, TextureUsage::DepthStencilAttachment)) desc.format = TextureFormat::D24_UNorm;
        desc.kind = kind;
        desc.mipLevels = kind == TextureKind::Cube ? 3u : 1u;
        return desc;
    }
};

// 测试手动推进查询完成边界，延迟和阶段耗时不依赖真实机器负载。
class DelayedTimer final : public FrameGpuTimer {
public:
    DelayedTimer(std::uint64_t& ready, double ms) : ready_(ready), ms_(ms) {}
    bool begin(std::uint64_t tag) override { tag_ = tag; return true; }
    void end(bool keep) override {
        if (keep) results_.push_back({tag_, ms_});
    }
    std::optional<FrameGpuTime> poll() override {
        if (results_.empty() || results_.front().tag > ready_) return {};
        const auto result = results_.front();
        results_.erase(results_.begin());
        return result;
    }
private:
    std::uint64_t& ready_;
    double ms_;
    std::uint64_t tag_ = 0;
    std::vector<FrameGpuTime> results_;
};

class TestContext final : public RenderContext {
public:
    std::uint64_t ready = 0;
    int passNumber = 0;
    std::unique_ptr<FrameGpuTimer> createFrameGpuTimer() override { return std::make_unique<DelayedTimer>(ready, 9.); }
    std::unique_ptr<FrameGpuTimer> createPassGpuTimer() override { return std::make_unique<DelayedTimer>(ready, ++passNumber); }
    struct BufferTransition {
        BufferRange range;
        BufferAccess previous;
        BufferAccess next;
    };
    bool transitionBuffer(const Buffer&, BufferRange range, BufferAccess previous, BufferAccess next) override {
        bufferTransitions.push_back({range, previous, next});
        return true;
    }
    bool transitionTexture(const Texture2D& texture, TextureAccess access, const TextureSubresourceRange&) override {
        ++transitions;
        if (&texture == rejectNextSample && access == TextureAccess::ShaderSample) {
            rejectNextSample = nullptr;
            return false;
        }
        return true;
    }
    std::unique_ptr<Shader> createShader(const std::string&) override { return {}; }
    std::unique_ptr<Texture2D> createTexture(const TextureDesc&, const TextureUpload2D*) override { return {}; }
    void bindTexture(std::uint32_t, const Texture2D*, TextureKind) override {}
    bool generateMipmaps(const Texture2D&) override { return false; }
    bool checkErrors(const char*) override { return true; }
    bool prepareFramebuffer(FrameBufferInfo&) override { return false; }
    bool beginRendering(FrameBufferInfo&) override { return false; }
    void endRendering() override {}
    void setDepthStencilState(const DepthStencilState&) override {}
    void bindPipeline(GraphicsPipeline&) override {}
    std::unique_ptr<Geometry> createGeometry(const GeometryDesc&, const void*, const void*) override { return {}; }
    void draw(const Geometry&, std::uint32_t, std::uint32_t, PrimitiveTopology) override {}
    void drawIndexed(const Geometry&, std::uint32_t, std::uint32_t, PrimitiveTopology) override {}
    int transitions = 0;
    const Texture2D* rejectNextSample = nullptr;
    std::vector<BufferTransition> bufferTransitions;
};

void verifyRenderQueueOrder() {
    TestContext context;
    const auto mesh = [&] {
        return std::make_shared<MeshResource>(context, std::vector<MeshVertex>(3),
            std::vector<unsigned>{0, 1, 2, 0, 2, 1}, false, false, false);
    };
    const auto base = std::make_shared<MaterialAsset>();
    const auto other = std::make_shared<MaterialAsset>();
    const auto first = std::make_shared<MaterialInstance>(base);
    const auto second = std::make_shared<MaterialInstance>(base);
    const auto meshes = std::array{mesh(), mesh(), mesh()};
    // 手列字典序，区分空宏、共同前缀、后续宏和程序名。两个实例与无覆盖的基础材质分别成组。
    const ShaderHandle shaders[] = {
        {"lit", {}}, {"lit", {"A"}}, {"lit", {"A", "Z"}}, {"lit", {"B"}}, {"lit2", {}}
    };
    for (const int count : {0, 1, 720}) {
        std::vector<RenderItem> source;
        // 参考键只含整数，最后一位显式记录各队列的提交顺序，不依赖资源地址或稳定排序实现。
        using Key = std::tuple<int, int, int, int, int>;
        std::vector<Key> opaque, shadow, transparent;
        for (int i = 0; i < count; ++i) {
            // 4 种材质和 3 个网格每 12 项配对一次，轮换着色器后每 60 项覆盖全部状态。
            const int mat = i % 4, geometry = i % 3, shader = (3 + i + i / 12) % 5;
            const int distance = 3 - (i / 60) % 3;
            auto& item = source.emplace_back();
            item.materialAsset = mat == 2 ? other : base;
            if (mat == 0 || mat == 3) item.materialInstance = mat == 0 ? first : second;
            item.meshResource = meshes[geometry];
            item.shaderSelection = std::make_shared<const ShaderHandle>(shaders[shader]);
            item.cameraDistance = float(distance);
            item.geometryRevision = i + 1;
            item.range = {i / 180 % 2 ? 3u : 0u, 3u};
            item.worldMatrix[3].x = float(i);
            if (i % 2) item.previousWorldMatrix = glm::mat4(float(i + 1));
            item.worldBounds.encapsulate({float(i), 0, 0});
            opaque.emplace_back(shader, mat, geometry, distance, i);
            // 阴影逆序提交，材质和网格的首次出现顺序也各自反转，忽略距离。
            shadow.emplace_back(shader, 3 - mat, 2 - geometry, 0, count - 1 - i);
            transparent.emplace_back(0, 0, 0, -distance, i);
        }
        RenderQueue queue;
        queue.items = source;
        for (std::size_t i = 0; i < source.size(); ++i) {
            queue.opaqueOrder.push_back(i);
            queue.shadowOrder.push_back(source.size() - 1 - i);
            queue.transparentOrder.push_back(i);
        }
        queue.sort();
        const auto check = [&](const auto& items, auto& keys, bool reversed, const char* message) {
            std::sort(keys.begin(), keys.end());
            require(items.size() == keys.size(), message);
            for (std::size_t i = 0; i < keys.size(); ++i) {
                const int index = std::get<4>(keys[i]);
                const auto& expected = source[reversed ? count - 1 - index : index];
                const auto& actual = items[i];
                require(actual.geometryRevision == expected.geometryRevision && actual.range == expected.range &&
                    actual.shaderSelection == expected.shaderSelection &&
                    actual.materialAsset == expected.materialAsset && actual.materialInstance == expected.materialInstance &&
                    actual.meshResource == expected.meshResource && actual.cameraDistance == expected.cameraDistance &&
                    actual.worldMatrix == expected.worldMatrix && actual.previousWorldMatrix == expected.previousWorldMatrix &&
                    actual.worldBounds.min == expected.worldBounds.min && actual.worldBounds.max == expected.worldBounds.max, message);
            }
        };
        check(queue.opaqueItems(), opaque, false, "opaque queue state, distance or stable order changed");
        check(queue.shadowCasters(), shadow, true, "shadow queue lost its independent submission order");
        check(queue.transparentItems(), transparent, false, "transparent queue lost stable back-to-front order");
    }
}

void verifyProfiler() {
    TestContext context;
    GraphProfiler profiler(context);
    RenderGraph graph;
    for (auto result : {Result::Success, Result::Success, Result::Failed}) {
        graph.addPass("same name", {}, [result](RenderContext*) { return result; }, RenderGraphPassPurpose::SideEffect);
    }
    auto record = [&](std::uint64_t id, RenderViewId view) {
        profiler.prepare(id, view);
        FrameTimingScope scope(profiler.graphTimer(), id);
        require(graph.executeForOutputs(&context, {}, &profiler), "profiling changed graph execution");
        scope.finish(true);
    };
    profiler.inspection.emplace();
    record(1, {4, 1});
    const auto frozen = profiler.inspection->snapshot;
    profiler.inspection.reset();
    require(frozen.frame == 1 && frozen.view == RenderViewId{4, 1} && frozen.passes.size() == 3 &&
        frozen.passes[0].order == 0 && frozen.passes[1].order == 1 && frozen.passes[2].executed &&
        frozen.passes[2].result.find("Failed") != std::string::npos, "snapshot mixed same-name callbacks");
    record(2, {4, 1});
    require(!profiler.latest().milliseconds, "read an unfinished query");
    context.ready = 1;
    record(3, {4, 1});
    const auto& first = profiler.latest();
    require(first.hostFrame == 1 && first.milliseconds == 9. && first.passes.size() == 3 &&
        first.passes[0].index == 0 && first.passes[0].milliseconds == 1. &&
        first.passes[1].index == 1 && first.passes[1].milliseconds == 2. &&
        !first.passes[2].milliseconds, "same-name or failed passes mixed");
    context.ready = 3;
    record(4, {4, 2});
    require(!profiler.latest().milliseconds, "reused slot leaked the old generation");
    for (unsigned i = 5; i <= 12; ++i) record(i, {4, 2});
    require(profiler.discarded() == 1, "expired sample not counted");
    context.ready = 4;
    record(13, {4, 2});
    require(!profiler.latest().milliseconds, "expired query matched a newer frame");
    context.ready = 12;
    record(14, {4, 2});
    require(profiler.latest().hostFrame == 12 && profiler.latest().passes[1].milliseconds == 2.,
        "failed to recover after expiration");
}

class TestBuffer final : public Buffer {
public:
    TestBuffer() : Buffer({64, BufferUsage::Storage, BufferHostAccess::Readback, "test buffer"}) {}
};

void verifyGraphBufferRanges() {
    TestBuffer buffer;
    TestContext context;
    RenderGraph graph;
    const auto handle = graph.importBuffer("partitioned storage", buffer, {0, 16}, BufferAccess::StorageWrite);
    require(graph.importBuffer("same storage", buffer, {16, 16}, BufferAccess::StorageRead, false) == handle &&
        !graph.importBuffer("conflict", buffer, {8, 8}, BufferAccess::HostRead).isValid() && !graph.getTexture(handle),
        "buffer imports did not preserve identity, reject conflicting scopes, or distinguish textures");

    std::string trace;
    const auto reader = graph.reservePass();
    const auto writer = graph.addPass("write adjacent ranges", {{handle, BufferAccess::StorageWrite, {8, 16}},
        {handle, BufferAccess::StorageWrite, {24, 8}}}, [&](RenderContext*, const RenderGraphPassInputs& inputs) {
        require(inputs.buffer(handle, {9, 4}) == &buffer && !inputs.buffer(handle, {20, 8}),
            "buffer access outside a single declared range was exposed");
        trace += 'W';
        return Result::Success;
    });
    RenderGraphResourceAccess consumed(handle, BufferAccess::StorageRead, {8, 24});
    consumed.producer = writer;
    require(graph.definePass(reader, "read produced range", {consumed}, [&](RenderContext*, const RenderGraphPassInputs& inputs) {
        require(inputs.buffer(handle, {8, 24}) == &buffer, "produced buffer range was unavailable");
        trace += 'R';
        return Result::Success;
    }, RenderGraphPassPurpose::SideEffect), "buffer consumer could not be recorded");
    graph.addPass("write unused tail", {{handle, BufferAccess::StorageWrite, {48, 16}}}, [](RenderContext*) {
        return Result::Success;
    });
    graph.addPass("read undefined interval", {{handle, BufferAccess::StorageRead, {32, 16}}}, [&](RenderContext*) {
        trace += '?';
        return Result::Success;
    }, RenderGraphPassPurpose::SideEffect);

    const auto inputReport = graph.inspectRequiredInputs();
    require(inputReport.validOrder && inputReport.missing.size() == 1 && inputReport.missing[0].firstMissingBytes &&
        inputReport.missing[0].firstMissingBytes->offset == 32 && inputReport.missing[0].firstMissingBytes->byteSize == 16,
        "undefined bytes were not reported precisely");
    require(graph.executeForOutputs(&context) && trace == "WR" && graph.stats().culledPassCount == 1 &&
        graph.stats().skippedPassCount == 1 && graph.stats().failedPassCount == 0, "buffer dependencies, culling or coverage were wrong");
    const auto& transitions = context.bufferTransitions;
    // 初始范围与阶段声明在 8/16/24/32 处分段，写入前仍保留各段导入的访问状态。
    require(transitions.size() == 6 && transitions[0].range.offset == 8 && transitions[0].range.byteSize == 8 &&
        transitions[0].previous == BufferAccess::StorageWrite && transitions[0].next == BufferAccess::StorageWrite &&
        transitions[1].range.offset == 16 && transitions[1].previous == BufferAccess::StorageRead &&
        transitions[3].range.offset == 8 && transitions[3].previous == BufferAccess::StorageWrite &&
        transitions[3].next == BufferAccess::StorageRead, "buffer barriers did not follow the exact overlapping intervals");
}

void verifyGraphBufferFailures() {
    TestBuffer buffer;
    TestContext context;
    RenderGraph graph;
    auto handle = graph.importBuffer("external", buffer, {0, 64}, BufferAccess::StorageRead);
    std::string trace;
    const auto pass = [&](const char* name, BufferAccess access, BufferRange range, Result result, char mark) {
        graph.addPass(name, {{handle, access, range}}, [&, result, mark](RenderContext*) {
            trace += mark;
            return result;
        }, RenderGraphPassPurpose::SideEffect);
    };
    pass("partial write failed", BufferAccess::StorageWrite, {16, 16}, Result::Failed, 'F');
    pass("unmodified bytes", BufferAccess::StorageRead, {0, 16}, Result::Success, 'R');
    pass("tainted bytes", BufferAccess::StorageRead, {16, 16}, Result::Success, '?');
    pass("skipped write", BufferAccess::StorageWrite, {32, 16}, Result::Skipped, 'S');
    pass("still readable", BufferAccess::HostRead, {32, 16}, Result::Success, 'H');
    pass("recover write", BufferAccess::StorageWrite, {16, 16}, Result::Success, 'W');
    require(graph.execute(&context) && trace == "FRSHW" && graph.stats().failedPassCount == 1 &&
        graph.stats().skippedPassCount == 2 && context.bufferTransitions.size() == 5 &&
        context.bufferTransitions[3].previous == BufferAccess::StorageRead &&
        context.bufferTransitions[4].previous == BufferAccess::StorageWrite, "failed and skipped writes lost content or hazard state");

    const auto invalid = [&](BufferRange range) {
        graph.clear();
        handle = graph.importBuffer("external", buffer);
        graph.addPass("invalid buffer uses", {{handle, BufferAccess::StorageWrite, {0, 16}},
            {handle, BufferAccess::StorageRead, range}}, [](RenderContext*) { return Result::Success; });
        require(!graph.execute(&context) && context.bufferTransitions.size() == 5, "invalid buffer graph recorded during validation");
    };
    invalid({8, 16});
    invalid({60, 8});
    invalid({0, 0});
}

void verifyGraphBufferHostReadOrder() {
    TestBuffer buffer;
    TestContext context;
    RenderGraph graph;
    auto handle = graph.importBuffer("readback", buffer);
    const auto success = [](RenderContext*) { return Result::Success; };
    graph.addPass("write readback data", {{handle, BufferAccess::StorageWrite, {8, 24}}}, success);
    graph.addPass("prepare host read", {{handle, BufferAccess::HostRead, {12, 12}}}, success, RenderGraphPassPurpose::SideEffect);
    graph.addPass("partially overwrite readback", {{handle, BufferAccess::StorageWrite, {20, 12}}}, success,
        RenderGraphPassPurpose::SideEffect);
    const bool validOrder = graph.inspectRequiredInputs().validOrder;
    const bool executed = graph.executeForOutputs(&context);
    require(!validOrder && !executed && context.bufferTransitions.empty(),
        "partial overwrite after host-read preparation was recorded");

    graph.clear();
    handle = graph.importBuffer("readback", buffer);
    const auto readback = graph.reservePass();
    std::string trace;
    const auto writer = graph.addPass("produce bytes", {{handle, BufferAccess::StorageWrite, {8, 16}}}, [&](RenderContext*) {
        trace += 'W';
        return Result::Success;
    });
    RenderGraphResourceAccess host(handle, BufferAccess::HostRead, {12, 12});
    host.producer = writer;
    require(graph.definePass(readback, "prepare host read after producer", {host}, [&](RenderContext*) {
        trace += 'H';
        return Result::Success;
    }, RenderGraphPassPurpose::SideEffect), "could not define the sorted HostRead pass");
    graph.addPass("write neighboring range", {{handle, BufferAccess::StorageWrite, {24, 8}}}, [&](RenderContext*) {
        trace += 'N';
        return Result::Success;
    }, RenderGraphPassPurpose::SideEffect);
    require(graph.inspectRequiredInputs().validOrder && graph.executeForOutputs(&context) && trace == "WHN",
        "sorted HostRead or a later non-overlapping write was rejected");
}

void verifyInvalidDeclarations() {
    TestContext context;
    TestTexture texture(TextureUsage::Sampled);
    RenderGraph graph;
    RenderGraph other;
    const auto stale = graph.importTexture("old", texture, true);
    graph.clear();
    const auto foreign = other.importTexture("foreign", texture, true);
    const auto fresh = graph.importTexture("current", texture, true);
    require(stale.index == fresh.index && foreign.index == fresh.index, "handle reuse fixture is invalid");
    require(!graph.getTexture(stale) && !graph.getTexture(foreign), "stale or foreign handle resolved");

    const auto expectInvalid = [&](RenderGraphResourceAccess access) {
        bool executed = false;
        graph.addPass("valid before invalid", {}, [&](RenderContext*) {
            executed = true;
            return Result::Success;
        });
        graph.addPass("invalid", {access}, [](RenderContext*) { return Result::Success; });
        require(!graph.execute(&context) && !executed && context.transitions == 0,
            "invalid graph began recording before validation");
        graph.clear();
    };
    expectInvalid({stale, TextureAccess::ShaderSample});
    graph.importTexture("current", texture, true);
    expectInvalid({foreign, TextureAccess::ShaderSample});
    expectInvalid({graph.importTexture("current", texture, true), TextureAccess::ShaderSample, {1, 1, 0, 1}});
    expectInvalid({graph.importTexture("current", texture, true), TextureAccess::ResolveSource});

    TestTexture cube(TextureUsage::Sampled, TextureKind::Cube);
    expectInvalid({graph.importTexture("cube mip", cube, true), TextureAccess::ShaderSample, {1, 1, 0, 0}});
    auto singleFace = RenderGraphResourceAccess::sampleIfWritten(graph.importTexture("cube face", cube, true));
    singleFace.range = {0, 0, 2, 1};
    expectInvalid(singleFace);

    RenderTargetDesc clearsDepth;
    clearsDepth.depth.enabled = true;
    const auto depth = graph.createTransientFramebuffer("cleared depth", clearsDepth).depth;
    expectInvalid({depth, RenderGraphAccess::Read, TextureAccess::DepthAttachment});
}

void verifySubresourcesAndFailure() {
    TestContext context;
    RenderGraph graph;
    TestTexture cube(TextureUsage::Sampled | TextureUsage::ColorAttachment, TextureKind::Cube);
    TestTexture resolved(TextureUsage::Sampled | TextureUsage::ResolveDestination);
    const auto cubemap = graph.importTexture("cube", cube);
    const auto output = graph.importTexture("resolve output", resolved);
    const TextureSubresourceRange written{1, 1, 2, 1};
    const TextureSubresourceRange otherFace{1, 1, 3, 1};
    const auto success = [](RenderContext*) { return Result::Success; };
    graph.addPass("partial write", {{cubemap, TextureAccess::ColorAttachment, written}}, success);
    graph.addPass("required read", {{cubemap, TextureAccess::ShaderSample}}, [](RenderContext*) -> Result {
        throw std::runtime_error("full read executed after a partial write");
    });
    graph.addPass("failed output set",
        {{cubemap, TextureAccess::ColorAttachment, otherFace}, {output, TextureAccess::ResolveDestination}},
        [](RenderContext*) { return Result::Failed; });
    graph.addPass("optional fallback", {RenderGraphResourceAccess::sampleIfWritten(cubemap),
        RenderGraphResourceAccess::sampleIfWritten(output)}, [&](RenderContext*, const RenderGraphPassInputs& inputs) {
            require(!inputs.sampledTexture(cubemap) && !inputs.sampledTexture(output),
                "a partially written or failed texture became available for sampling");
            return Result::Success;
        });
    graph.addPass("skip without modification",
        {{cubemap, RenderGraphAccess::ReadWrite, TextureAccess::ColorAttachment, written}},
        [](RenderContext*) { return Result::Skipped; });
    require(graph.execute(&context) && context.transitions == 4, "unexpected subresource transition count");
    require(graph.wasWritten(cubemap, written) && !graph.wasWritten(cubemap) &&
        !graph.wasWritten(cubemap, otherFace) && !graph.wasWritten(output), "partial or failed write escaped its range");
    require(graph.stats().skippedPassCount == 2 && graph.stats().failedPassCount == 1,
        "incorrect graph pass outcomes");

    graph.clear();
    const auto external = graph.importTexture("initialized import", cube, true);
    graph.addPass("external read", {{external, TextureAccess::ShaderSample, {0, 3, 0, 6}}},
        [&](RenderContext*, const RenderGraphPassInputs& inputs) {
            require(inputs.sampledTexture(external) == &cube, "an explicit full sampling view was not prepared");
            return Result::Success;
        });
    require(graph.execute(&context) && context.transitions == 5 && !graph.wasWritten(external),
        "initialized import was treated as unwritten or published as a current frame output");
}

void verifyAttachmentLoads() {
    TestContext context;
    RenderGraph graph;
    TestTexture colorCube(TextureUsage::ColorAttachment, TextureKind::Cube);
    TestTexture depthCube(TextureUsage::DepthStencilAttachment, TextureKind::Cube);
    const auto color = graph.importTexture("color", colorCube);
    const TextureSubresourceRange testFace{0, 1, 4, 1};
    const auto depth = graph.importInitializedTexture("depth", depthCube, testFace);
    ColorAttachment colorView;
    colorView.subresource = {2, 3};
    DepthStencilAttachment depthView;
    depthView.subresource = {1, 2};
    const auto success = [](RenderContext*) { return Result::Success; };
    const auto mustSkip = [](RenderContext*) -> Result { throw std::runtime_error("loaded an undefined attachment"); };

    colorView.action = AttachmentAction::Load;
    const auto loadColor = RenderGraphResourceAccess::colorAttachment(color, colorView);
    graph.addPass("load before clear", {loadColor}, mustSkip);
    depthView.action = AttachmentAction::Load;
    const auto loadDepth = RenderGraphResourceAccess::depthAttachment(depth, depthView, DepthAttachmentUse::Write);
    require(loadDepth.access == RenderGraphAccess::ReadWrite, "writable loaded depth must publish its writes");
    graph.addPass("load writable depth before clear", {loadDepth}, mustSkip);
    depthView.action = AttachmentAction::Clear;
    colorView.action = AttachmentAction::Clear;
    graph.addPass("clear selected faces", {RenderGraphResourceAccess::colorAttachment(color, colorView),
        RenderGraphResourceAccess::depthAttachment(depth, depthView, DepthAttachmentUse::TestOnly)}, success);
    depthView.action = AttachmentAction::Load;
    depthView.subresource = {0, 4};
    graph.addPass("preserve color and test imported depth", {loadColor,
        RenderGraphResourceAccess::depthAttachment(depth, depthView, DepthAttachmentUse::TestOnly)}, success);
    require(graph.execute(&context) && graph.stats().skippedPassCount == 2 && loadColor.access == RenderGraphAccess::ReadWrite &&
        graph.wasWritten(color, {2, 1, 3, 1}) && !graph.wasWritten(color, {2, 1, 2, 1}) &&
        graph.wasWritten(depth, {1, 1, 2, 1}) && !graph.wasWritten(depth, testFace),
        "attachment load/clear changed unrelated subresources or published test-only depth");
    depthView.storeAction = AttachmentStoreAction::Discard;
    const auto discardDepth = RenderGraphResourceAccess::depthAttachment(depth, depthView, DepthAttachmentUse::TestOnly);
    bool skipDiscard = true;
    int depthReads = 0;
    graph.addPass("discard loaded depth", {discardDepth}, [&](RenderContext*) {
        return skipDiscard ? Result::Skipped : Result::Success;
    });
    graph.addPass("read depth after discard", {{depth, RenderGraphAccess::Read, TextureAccess::DepthAttachment, testFace}},
        [&](RenderContext*) { ++depthReads; return Result::Success; });
    require(graph.execute(&context) && depthReads == 1, "skipped discard lost the loaded depth");
    skipDiscard = false;
    require(graph.execute(&context) && depthReads == 1 && graph.wasWritten(depth, {1, 1, 2, 1}),
        "test-only depth discard retained contents or invalidated a sibling face");
}

void verifyTextureProducers() {
    TestContext context;
    TestTexture texture(TextureUsage::Sampled | TextureUsage::ColorAttachment, TextureKind::Cube);
    RenderGraph graph;
    const auto cube = graph.importTexture("versioned cube", texture, true);
    const auto base = graph.addPass("write cube", {{cube, TextureAccess::ColorAttachment}},
        [](RenderContext*) { return Result::Success; });
    const TextureSubresourceRange face{0, 1, 3, 1};
    RenderGraphResourceAccess edit(cube, RenderGraphAccess::ReadWrite, TextureAccess::ColorAttachment, face);
    edit.producer = base;
    auto editResult = Result::Success;
    const auto modified = graph.addPass("edit face", {edit}, [&](RenderContext*) { return editResult; });
    auto sampleBase = RenderGraphResourceAccess::sampleIfWritten(cube);
    sampleBase.producer = base;
    bool sawFullBase = false;
    graph.addPass("sample original cube", {sampleBase}, [&](RenderContext*, const RenderGraphPassInputs& inputs) {
        sawFullBase = inputs.sampledTexture(cube) == &texture;
        return Result::Success;
    });
    // 仅访问指定面的附件加载可消费这次局部写入，下一个面仍来自原生产者。
    auto loadEdited = edit;
    loadEdited.producer = modified;
    bool sawEdited = false;
    graph.addPass("load edited face", {loadEdited}, [&](RenderContext*) { sawEdited = true; return Result::Skipped; });
    auto loadOther = edit;
    loadOther.range.firstLayer++;
    bool sawOther = false;
    graph.addPass("load untouched face", {loadOther}, [&](RenderContext*) { sawOther = true; return Result::Skipped; });
    for (auto result : {Result::Success, Result::Skipped, Result::Failed}) {
        editResult = result;
        sawFullBase = sawEdited = sawOther = false;
        require(graph.execute(&context) && sawFullBase == (result == Result::Skipped) &&
            sawEdited == (result == Result::Success) && sawOther, "producer version leaked across writes or cube faces");
    }
    sampleBase.producer = modified;
    graph.addPass("partial writer cannot supply full cube", {sampleBase}, [](RenderContext*) { return Result::Success; });
    const int transitions = context.transitions;
    require(!graph.execute(&context) && context.transitions == transitions, "accepted an incomplete version declaration");
    graph.clear();
    auto current = graph.importTexture("new frame", texture, true);
    graph.addPass("new writer", {{current, TextureAccess::ColorAttachment}}, [](RenderContext*) { return Result::Success; });
    auto stale = RenderGraphResourceAccess::sampleIfWritten(current);
    stale.producer = base;
    graph.addPass("stale producer", {stale}, [](RenderContext*) { return Result::Success; });
    require(!graph.execute(&context) && context.transitions == transitions, "accepted a producer from a previous graph frame");
}

void verifyReadBeforeVersionOverwrite() {
    TestContext context;
    TestTexture x(TextureUsage::Sampled | TextureUsage::ColorAttachment);
    TestTexture y(TextureUsage::Sampled | TextureUsage::ColorAttachment);
    enum class Reader { Required, Optional, WithSideOutput };
    for (auto mode : {Reader::Required, Reader::Optional, Reader::WithSideOutput}) {
        RenderGraph graph;
        const auto color = graph.importTexture("X", x);
        const auto side = graph.importTexture("Y", y);
        const auto edit = graph.reservePass();
        const auto reader = graph.reservePass();
        std::string trace;
        const auto producer = graph.addPass("produce X", {{color, TextureAccess::ColorAttachment}},
            [&](RenderContext*) { trace += 'P'; return Result::Success; });
        RenderGraphResourceAccess load(color, RenderGraphAccess::ReadWrite, TextureAccess::ColorAttachment);
        load.producer = producer;
        auto sample = RenderGraphResourceAccess::sampleIfWritten(color);
        sample.producer = producer;
        sample.optional = mode == Reader::Optional;
        std::vector<RenderGraphResourceAccess> edits{load}, reads{sample};
        if (mode == Reader::WithSideOutput) {
            reads.emplace_back(side, TextureAccess::ColorAttachment);
            edits.emplace_back(side, TextureAccess::ShaderSample).producer = reader;
        }
        graph.definePass(edit, "edit X", std::move(edits),
            [&](RenderContext*) { trace += 'A'; return Result::Success; });
        graph.definePass(reader, "read X", std::move(reads), [&](RenderContext*, const RenderGraphPassInputs& inputs) {
            require(inputs.sampledTexture(color) == &x, "a competing edit displaced the requested version");
            trace += 'R';
            return Result::Success;
        });
        require(graph.execute(&context) && trace == "PRA" && !graph.stats().skippedPassCount,
            "a version overwrite ran before another reader of the same producer");
        graph.addPass("competing overwrite", {load}, [](RenderContext*) { return Result::Success; });
        const int transitions = context.transitions;
        require(!graph.execute(&context) && context.transitions == transitions,
            "accepted two in-place successors of a single version");
    }
}

void verifyImplicitOverwriteOrder() {
    TestContext context;
    for (bool discard : {false, true}) {
        TestTexture depth(TextureUsage::DepthStencilAttachment);
        RenderGraph graph;
        const auto x = graph.importTexture("X", depth);
        const auto edit = graph.reservePass();
        std::string trace;
        RenderGraphResourceAccess update(x, discard ? RenderGraphAccess::Read : RenderGraphAccess::ReadWrite,
            TextureAccess::DepthAttachment);
        if (discard) update.storeAction = AttachmentStoreAction::Discard;
        graph.addPass("consume current depth", {update}, [&](RenderContext*) { trace += 'U'; return Result::Success; });
        const auto producer = graph.addPass("produce depth", {{x, TextureAccess::DepthAttachment}},
            [&](RenderContext*) { trace += 'P'; return Result::Success; });
        RenderGraphResourceAccess load(x, RenderGraphAccess::ReadWrite, TextureAccess::DepthAttachment);
        load.producer = producer;
        graph.definePass(edit, "edit depth", {load}, [&](RenderContext*) { trace += 'A'; return Result::Success; });
        require(graph.execute(&context) && trace == "PAU" && graph.stats().skippedPassCount == 0 &&
            graph.wasWritten(x) == !discard, "unversioned load lost its predecessor or failed to discard");
    }

    RenderGraph graph;
    TestTexture x(TextureUsage::ColorAttachment), y(TextureUsage::ColorAttachment | TextureUsage::Sampled);
    const auto color = graph.importTexture("X", x), signal = graph.importTexture("Y", y);
    const auto edit = graph.reservePass(), overwrite = graph.reservePass();
    std::string trace;
    const auto producer = graph.addPass("produce X", {{color, TextureAccess::ColorAttachment}},
        [&](RenderContext*) { trace += 'P'; return Result::Success; });
    RenderGraphResourceAccess load(color, RenderGraphAccess::ReadWrite, TextureAccess::ColorAttachment);
    load.producer = producer;
    graph.definePass(edit, "edit X and emit Y", {load, {signal, TextureAccess::ColorAttachment}},
        [&](RenderContext*) { trace += 'A'; return Result::Success; });
    RenderGraphResourceAccess wait(signal, TextureAccess::ShaderSample);
    wait.producer = edit;
    graph.definePass(overwrite, "overwrite X after Y", {wait, {color, TextureAccess::ColorAttachment}},
        [&](RenderContext*) { trace += 'U'; return Result::Success; });
    require(graph.execute(&context) && trace == "PAU", "write chain ordering ignored another texture's dependency");

    graph.clear();
    trace.clear();
    TestTexture depth(TextureUsage::DepthStencilAttachment);
    const auto depthView = graph.importTexture("depth", depth);
    const auto yView = graph.importTexture("Y", y);
    const auto discard = graph.reservePass(), change = graph.reservePass();
    graph.addPass("update current depth", {{depthView, RenderGraphAccess::ReadWrite, TextureAccess::DepthAttachment}},
        [&](RenderContext*) { trace += 'U'; return Result::Success; });
    const auto first = graph.addPass("initialize depth", {{depthView, TextureAccess::DepthAttachment}},
        [&](RenderContext*) { trace += 'P'; return Result::Success; });
    RenderGraphResourceAccess editDepth(depthView, RenderGraphAccess::ReadWrite, TextureAccess::DepthAttachment);
    editDepth.producer = first;
    graph.definePass(change, "edit depth and emit Y", {editDepth, {yView, TextureAccess::ColorAttachment}},
        [&](RenderContext*) { trace += 'A'; return Result::Success; });
    RenderGraphResourceAccess sampleY(yView, TextureAccess::ShaderSample);
    sampleY.producer = change;
    RenderGraphResourceAccess discardDepth(depthView, TextureAccess::DepthAttachment);
    discardDepth.storeAction = AttachmentStoreAction::Discard;
    graph.definePass(discard, "discard after Y", {sampleY, discardDepth},
        [&](RenderContext*) { trace += 'W'; return Result::Success; });
    require(graph.execute(&context) && trace == "PAUW" && !graph.stats().skippedPassCount && !graph.wasWritten(depthView),
        "an unrelated discard displaced the previous version before its implicit load");
}

void verifyPassOrder() {
    TestContext context;
    RenderGraph graph;
    TestTexture texture(TextureUsage::Sampled | TextureUsage::ColorAttachment);
    const auto color = graph.importTexture("ordered color", texture);
    const auto consumer = graph.reservePass();
    std::string trace;
    const auto record = [&](char name) {
        return [&, name](RenderContext*) { trace += name; return Result::Success; };
    };
    graph.addPass("independent", {}, record('I'));
    const auto producer = graph.addPass("write color", {{color, TextureAccess::ColorAttachment}}, record('W'));
    RenderGraphResourceAccess sample(color, TextureAccess::ShaderSample);
    sample.producer = producer;
    require(graph.definePass(consumer, "read color", {sample}, record('R')) &&
        !graph.definePass(consumer, "duplicate", {}, record('X')), "reserved pass defined more than once");
    graph.addPass("replace color", {{color, TextureAccess::ColorAttachment}}, record('N'));
    require(graph.execute(&context) && trace == "IWRN", "unstable ordering or overwrite before version read");

    graph.clear();
    trace.clear();
    TestTexture depthCube(TextureUsage::DepthStencilAttachment, TextureKind::Cube);
    const auto depth = graph.importInitializedTexture("depth cube", depthCube);
    const auto signal = graph.importTexture("signal", texture);
    const auto delayed = graph.reservePass();
    const TextureSubresourceRange face{0, 1, 1, 1}, otherMip{1, 1, 1, 1};
    graph.addPass("first overwrite", {{depth, TextureAccess::DepthAttachment, face}}, record('A'));
    graph.addPass("second overwrite", {{depth, TextureAccess::DepthAttachment, face}}, record('B'));
    graph.addPass("independent mip", {{depth, TextureAccess::DepthAttachment, otherMip}}, record('M'));
    const auto signalWriter = graph.addPass("signal", {{signal, TextureAccess::ColorAttachment}}, record('S'));
    RenderGraphResourceAccess waitForSignal(signal, TextureAccess::ShaderSample);
    waitForSignal.producer = signalWriter;
    require(graph.definePass(delayed, "read original depth", {waitForSignal,
        {depth, RenderGraphAccess::Read, TextureAccess::DepthAttachment, face}}, record('D')) &&
        graph.execute(&context) && trace == "MSDAB", "lost ordering of aliased accesses or serialized unrelated mip");

    graph.clear();
    TestTexture second(TextureUsage::Sampled | TextureUsage::ColorAttachment);
    const auto a = graph.importTexture("cycle a", texture), b = graph.importTexture("cycle b", second);
    const auto left = graph.reservePass();
    auto readA = RenderGraphResourceAccess::sampleIfWritten(a);
    readA.producer = left;
    const auto right = graph.addPass("right", {readA, {b, TextureAccess::ColorAttachment}}, record('B'));
    RenderGraphResourceAccess readB(b, TextureAccess::ShaderSample);
    readB.producer = right;
    const int transitions = context.transitions;
    require(!graph.execute(&context) && !graph.definePass(consumer, "stale", {}, record('X')),
        "accepted an empty reservation or stale definition");
    require(graph.definePass(left, "left", {readB, {a, TextureAccess::ColorAttachment}}, record('A')) &&
        !graph.execute(&context) && context.transitions == transitions && trace == "MSDAB",
        "cyclic graph allocated work or ran a callback");
}

void verifyOutputCulling() {
    TestContext context;
    RenderGraph graph;
    TestTexture base(TextureUsage::Sampled | TextureUsage::ColorAttachment);
    TestTexture effect(TextureUsage::ColorAttachment);
    TestTexture depth(TextureUsage::DepthStencilAttachment, TextureKind::Cube);
    const auto color = graph.importTexture("base", base), preferred = graph.importTexture("effect", effect);
    const auto cube = graph.importTexture("depth", depth);
    const auto hdr = graph.exportTexture("HDR", {color, preferred});
    const TextureSubresourceRange face{0, 1, 3, 1}, unusedFace{0, 1, 4, 1};
    std::string trace;
    const auto record = [&](char name, Result result = Result::Success) {
        return [&, name, result](RenderContext*) { trace += name; return result; };
    };
    graph.addPass("base", {{color, TextureAccess::ColorAttachment}}, record('B'));
    graph.addPass("skipped replacement", {{color, TextureAccess::ColorAttachment}}, record('S', Result::Skipped));
    graph.addPass("unused face", {{cube, TextureAccess::DepthAttachment, unusedFace}}, record('X'));
    graph.addPass("depth for readback", {{cube, TextureAccess::DepthAttachment, face}}, record('D'));
    graph.addPass("readback", {{cube, RenderGraphAccess::Read, TextureAccess::DepthAttachment, face}},
        record('R'), RenderGraphPassPurpose::SideEffect);
    graph.addPass("effect", {RenderGraphResourceAccess::sampleIfWritten(color), {preferred, TextureAccess::ColorAttachment}},
        [&](RenderContext*, const RenderGraphPassInputs& inputs) {
            require(inputs.sampledTexture(color) == &base, "culled optional producer or prior fallback write");
            trace += 'E';
            return Result::Failed;
        });
    graph.addPass("unobserved callback", {}, record('X'));
    GraphProfiler inspection(context);
    inspection.prepare(123, {7, 1});
    auto& debug = inspection.inspection.emplace();
    debug.attachment = "effect";
    bool copied = false;
    debug.copy = [&](const Texture2D&) { copied = true; };
    require(graph.executeForOutputs(&context, {}, &inspection) && trace == "BSDRE" && graph.exportedTexture(hdr) == &base &&
        graph.stats().culledPassCount == 2 && graph.stats().skippedPassCount == 1 && graph.stats().failedPassCount == 1,
        "culling lost a root, fallback candidate or subresource boundary");
    // S 跳过后仍读 B 写出的 P0，X 被裁剪。E 虽然执行，但写入失败，不能抓取旧内容。
    const auto& passes = debug.snapshot.passes;
    std::cout << "Inspection: " << copied << " " << passes[1].result << " " << passes[2].result << " "
        << passes[4].dependencies.size() << " " << passes[4].uses.front().before << " "
        << passes[5].uses.front().before << " " << passes[5].uses.back().after << " "
        << debug.snapshot.resources[0].first.value_or(999) << "-" << debug.snapshot.resources[0].last.value_or(999) << "\n";
    require(!copied && passes.size() == 7 && passes[1].result.find("Skipped") != std::string::npos &&
        !passes[2].order && !passes[2].executed && passes[2].result.find("裁剪") != std::string::npos &&
        passes[4].dependencies == std::vector<std::size_t>{3} && passes[4].uses.front().before == "m0/L3=P3" &&
        passes[5].uses.front().before == "m0/L0=P0" && passes[5].uses.back().after == "m0/L0=未定义" &&
        debug.snapshot.resources[0].first == 0 && debug.snapshot.resources[0].last == 4,
        "snapshot lost dependency, lifetime, skip or failed write");
    trace.clear();
    require(graph.execute(&context) && trace == "BSXDREX" && !graph.stats().culledPassCount,
        "full graph execution omitted an unmarked callback");

    graph.clear();
    const auto source = graph.importTexture("versioned input", base);
    graph.addPass("obsolete write", {{source, TextureAccess::ColorAttachment}}, record('X'));
    const auto producer = graph.addPass("selected write", {{source, TextureAccess::ColorAttachment}}, record('P'));
    auto replacement = Result::Skipped;
    graph.addPass("later write", {{source, TextureAccess::ColorAttachment}},
        [&](RenderContext*) { trace += 'W'; return replacement; });
    auto sample = RenderGraphResourceAccess::sampleIfWritten(source);
    sample.producer = producer;
    graph.addPass("observe version", {sample}, [&](RenderContext*, const RenderGraphPassInputs& inputs) {
        trace += inputs.sampledTexture(source) ? 'R' : '-';
        return Result::Success;
    }, RenderGraphPassPurpose::SideEffect);
    for (auto result : {Result::Skipped, Result::Success}) {
        trace.clear();
        replacement = result;
        require(graph.executeForOutputs(&context) && trace == (result == Result::Skipped ? "PWR" : "PW-") &&
            graph.stats().culledPassCount == 1, "version culling lost the optional producer or a later overwrite");
    }
}

void verifyTextureExports() {
    TestContext context;
    TestTexture base(TextureUsage::ColorAttachment), effect(TextureUsage::ColorAttachment);
    RenderGraph graph;
    const auto scene = graph.importTexture("scene", base);
    const auto lens = graph.importTexture("lens", effect, true);
    const auto hdr = graph.exportTexture("HDR", {scene, lens});
    const auto effectOnly = graph.exportTexture("effect only", {lens});
    const auto empty = graph.exportTexture("disabled", {});
    auto effectResult = Result::Skipped;
    graph.addPass("scene", {{scene, TextureAccess::ColorAttachment}}, [&](RenderContext*) {
        require(!graph.exportedTexture(hdr) && graph.exportedTextureName(hdr).empty(), "published a frame while its graph was executing");
        return Result::Success;
    });
    graph.addPass("effect", {{lens, TextureAccess::ColorAttachment}}, [&](RenderContext*) { return effectResult; });
    require(!graph.exportedTexture(hdr) && graph.execute(&context) && graph.exportedTexture(hdr) == &base &&
        graph.exportedTextureName(hdr) == "scene" &&
        !graph.exportedTexture(effectOnly) && !graph.exportedTexture(empty), "published imported or absent output");
    effectResult = Result::Success;
    require(graph.execute(&context) && graph.exportedTexture(hdr) == &effect && graph.exportedTextureName(hdr) == "lens" &&
        graph.exportedTexture(effectOnly) == &effect, "did not publish the highest-priority written output");
    effectResult = Result::Failed;
    require(graph.execute(&context) && graph.exportedTexture(hdr) == &base && graph.exportedTextureName(hdr) == "scene" &&
        !graph.exportedTexture(effectOnly) && graph.exportedTextureName(effectOnly).empty(), "failed producer leaked its previous output");
    graph.clear();
    const auto next = graph.importTexture("next", base);
    const auto nextExport = graph.exportTexture("next", {next});
    graph.addPass("write next", {{next, TextureAccess::ColorAttachment}}, [](RenderContext*) { return Result::Success; });
    require(graph.execute(&context) && graph.exportedTexture(nextExport) == &base && graph.exportedTextureName(nextExport) == "next" &&
        !graph.exportedTexture(hdr) && graph.exportedTextureName(hdr).empty(),
        "old export resolved after clear and slot reuse");
    graph.exportTexture("stale candidate", {scene});
    const int previousTransitions = context.transitions;
    require(!graph.execute(&context) && !graph.exportedTexture(nextExport) && context.transitions == previousTransitions,
        "invalid export left a result published or started recording");
}

void verifyRequiredInputReport() {
    TestContext context;
    TestTexture depth(TextureUsage::DepthStencilAttachment, TextureKind::Cube);
    TestTexture color(TextureUsage::ColorAttachment | TextureUsage::Sampled);
    RenderGraph graph;
    const auto cube = graph.importInitializedTexture("cube", depth, {0, 1, 3, 1});
    const auto out = graph.importTexture("color", color, true);
    int writes = 0;
    const auto writer = graph.addPass("produce color", {{cube, RenderGraphAccess::Read,
        TextureAccess::DepthAttachment, {0, 2, 3, 1}}, {out, TextureAccess::ColorAttachment}},
        [&](RenderContext*) { ++writes; return Result::Failed; });
    RenderGraphResourceAccess pinned(out, TextureAccess::ShaderSample);
    pinned.producer = writer;
    graph.addPass("read produced color", {pinned}, [](RenderContext*) { return Result::Success; });
    pinned.optional = true;
    graph.addPass("optional color", {pinned}, [](RenderContext*) { return Result::Success; });
    graph.addPass("read any color", {{out, TextureAccess::ShaderSample}}, [](RenderContext*) { return Result::Success; });
    auto report = graph.inspectRequiredInputs();
    require(report.validOrder && report.missing.size() == 2 && report.missing[0].pass == "produce color" &&
        report.missing[0].resource == "cube" && report.missing[0].firstMissing.mipLevel == 1 &&
        report.missing[0].firstMissing.layer == 3 && report.missing[1].pass == "read produced color" &&
        report.missing[1].resource == "color" && !writes && !context.transitions,
        "required input report conflated partial imports, pinned and optional inputs");
    graph.importInitializedTexture("other mip", depth, {1, 1, 3, 1});
    report = graph.inspectRequiredInputs();
    require(report.validOrder && report.missing.empty() && !writes && !context.transitions,
        "required input report did not recover after completing the import");
    require(graph.execute(&context) && writes == 1 && graph.stats().failedPassCount == 1 &&
        graph.stats().skippedPassCount == 2, "runtime failure was lost after a clean preflight");
    graph.reservePass();
    require(!graph.inspectRequiredInputs().validOrder, "invalid graph received a clean input report");
}

void verifyImportedSubresources() {
    TestContext context;
    TestTexture cube(TextureUsage::Sampled | TextureUsage::DepthStencilAttachment, TextureKind::Cube);
    RenderGraph graph;
    const TextureSubresourceRange a{1, 1, 2, 1}, b{0, 1, 5, 1};
    const auto handle = graph.importInitializedTexture("shadow cube", cube, a);
    require(handle.isValid() && graph.importInitializedTexture("second face", cube, b) == handle &&
        !graph.importInitializedTexture("outside cube", cube, {1, 1, 5, 2}).isValid(), "invalid import range or identity");
    int known = 0, otherMip = 0, otherLayer = 0, fullSamples = 0;
    const auto addDepthRead = [&](TextureSubresourceRange range, int& count) {
        graph.addPass("load depth", {{handle, RenderGraphAccess::Read, TextureAccess::DepthAttachment, range}},
            [&count](RenderContext*) { ++count; return Result::Success; });
    };
    addDepthRead(a, known);
    addDepthRead(b, known);
    addDepthRead({0, 1, 2, 1}, otherMip);
    addDepthRead({1, 1, 5, 1}, otherLayer);
    graph.addPass("sample whole cube", {{handle, TextureAccess::ShaderSample}},
        [&](RenderContext*, const RenderGraphPassInputs& inputs) {
            require(inputs.sampledTexture(handle) == &cube, "full import prepared the wrong texture");
            ++fullSamples;
            return Result::Success;
        });
    require(graph.execute(&context) && known == 2 && otherMip == 0 && otherLayer == 0 && fullSamples == 0 &&
        graph.stats().skippedPassCount == 3 && graph.stats().importedResourceCount == 1 && !graph.wasWritten(handle, a),
        "partial imports leaked contents to another mip, layer or full view");
    require(graph.importTexture("complete", cube, true) == handle && graph.execute(&context) &&
        known == 4 && otherMip == 1 && otherLayer == 1 && fullSamples == 1 && !graph.wasWritten(handle),
        "legacy full import did not extend initial contents for the next execution");
}

void verifyOptionalSampleRequiresWrite() {
    TestContext context;
    RenderGraph graph;
    TestTexture texture(TextureUsage::Sampled | TextureUsage::ColorAttachment);
    TestTexture emptyTexture(TextureUsage::Sampled);
    const auto input = graph.importTexture("initialized import", texture, true);
    const auto empty = graph.importTexture("undefined import", emptyTexture);
    const auto optionalSample = RenderGraphResourceAccess::sampleIfWritten(input);
    graph.addPass("optional before write", {optionalSample}, [&](RenderContext*, const RenderGraphPassInputs& inputs) {
        require(!inputs.sampledTexture(input) && !graph.wasWritten(input) && context.transitions == 0,
            "an initialized import was prepared as an optional current-frame sample before it was written");
        return Result::Success;
    });
    const std::vector<RenderGraphResourceAccess> available{RenderGraphResourceAccess::sampleIfAvailable(input),
        RenderGraphResourceAccess::sampleIfAvailable(empty)};
    context.rejectNextSample = &texture;
    graph.addPass("optional cached sample rejected", available, [&](RenderContext*, const RenderGraphPassInputs& inputs) {
        require(!inputs.sampledTexture(input) && !inputs.sampledTexture(empty),
            "an optional import ignored a failed transition or sampled undefined data");
        return Result::Success;
    });
    graph.addPass("optional cached sample retried", available, [&](RenderContext*, const RenderGraphPassInputs& inputs) {
        require(inputs.sampledTexture(input) == &texture && !inputs.sampledTexture(empty) && !graph.wasWritten(input),
            "an initialized optional import was unavailable without a current-frame write");
        return Result::Success;
    });
    graph.addPass("required read of initialized import", {{input, TextureAccess::ShaderSample}},
        [&](RenderContext*, const RenderGraphPassInputs& inputs) {
            require(inputs.sampledTexture(input) == &texture && !graph.wasWritten(input),
                "required read no longer accepts an initialized import");
            return Result::Success;
        });
    graph.addPass("write import", {{input, TextureAccess::ColorAttachment}},
        [](RenderContext*) { return Result::Success; });
    graph.addPass("optional after write", {optionalSample}, [&](RenderContext*, const RenderGraphPassInputs& inputs) {
        require(inputs.sampledTexture(input) == &texture && graph.wasWritten(input),
            "optional sample did not become available after a successful write");
        return Result::Success;
    });
    require(graph.execute(&context) && context.transitions == 5 && graph.stats().skippedPassCount == 0 &&
        graph.stats().failedPassCount == 0, "optional sample affected required graph execution");
}

void verifyOptionalSampleTransition() {
    TestContext context;
    RenderGraph graph;
    TestTexture sceneTexture(TextureUsage::Sampled | TextureUsage::ColorAttachment);
    TestTexture bloomTexture(TextureUsage::Sampled | TextureUsage::ColorAttachment);
    const auto scene = graph.importTexture("scene", sceneTexture);
    const auto bloom = graph.importTexture("bloom", bloomTexture);
    const FrameColorCandidates candidates{scene, bloom};
    const auto hdr = graph.exportTexture("HDR", candidates);
    graph.addPass("produce", {{scene, TextureAccess::ColorAttachment}, {bloom, TextureAccess::ColorAttachment}},
        [](RenderContext*) { return Result::Success; });
    const std::vector<RenderGraphResourceAccess> samples{
        {scene, TextureAccess::ShaderSample}, RenderGraphResourceAccess::sampleIfWritten(bloom)};
    const Texture2D* selected = nullptr;
    const Texture2D* retried = nullptr;
    context.rejectNextSample = &bloomTexture;
    graph.addPass("use scene fallback", samples, [&](RenderContext*, const RenderGraphPassInputs& inputs) {
        selected = resolveSampledFrameColor(inputs, candidates);
        return Result::Success;
    });
    graph.addPass("retry preferred input", samples, [&](RenderContext*, const RenderGraphPassInputs& inputs) {
        retried = resolveSampledFrameColor(inputs, candidates);
        return Result::Success;
    });
    require(graph.execute(&context) && graph.stats().failedPassCount == 0 &&
        selected == &sceneTexture && retried == &bloomTexture,
        "optional transition failure did not stay local to its consumer");
    require(graph.wasWritten(bloom) && graph.exportedTexture(hdr) == &bloomTexture,
        "read transition failure erased a successfully written result");
}
}

int main() {
    try {
        volume_test::verifyProfiles();
        verifyProfiler();
        verifyRenderQueueOrder();
        verifyBoundsAndFrustum();
        verifyWorldTransformUpdates();
        verifySceneSampling();
        verifyDynamicResolutionPolicy();
        verifyDirectionalShadowFit();
        verifyFrameUniformAlignment();
        verifyGraphicsResourceBudget();
        verifyPostProcessPresets();
        verifyInvalidDeclarations();
        verifyGraphBufferRanges();
        verifyGraphBufferFailures();
        verifyGraphBufferHostReadOrder();
        verifySubresourcesAndFailure();
        verifyAttachmentLoads();
        verifyTextureExports();
        verifyOutputCulling();
        verifyTextureProducers();
        verifyPassOrder();
        verifyReadBeforeVersionOverwrite();
        verifyImplicitOverwriteOrder();
        verifyImportedSubresources();
        verifyRequiredInputReport();
        verifyOptionalSampleRequiresWrite();
        verifyOptionalSampleTransition();
        return 0;
    }
    catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
