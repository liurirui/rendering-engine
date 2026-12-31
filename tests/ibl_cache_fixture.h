#pragma once

#include "hdr_test_source.h"
#include "mesh_upload_fixture.h"
#include <Engine/Assets/AssetManager.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Base/Camera.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/Scene/Scene.h>
#include <array>
#include <chrono>
#include <cmath>
#include <iterator>

namespace realtimerenderingengine::testing {
void failNextStbAllocation();
}

namespace shader_test {

inline void verifyIblSubmissionLifetime() {
    using namespace realtimerenderingengine;
    class CacheTexture final : public Texture2D {
    public:
        CacheTexture() : Texture2D(TextureDesc{}) {}
    };
    IBLCache cache;
    const auto texture = std::make_shared<CacheTexture>();
    const auto first = std::make_shared<FrameSubmission>();
    const auto next = std::make_shared<FrameSubmission>();
    const IBLEnvironmentKey environment;
    const IBLBrdfKey brdf;
    cache.storeEnvironment(environment, {texture, texture}, first);
    cache.storeBrdf(brdf, texture, first);
    require(cache.findEnvironment(environment, first).irradiance == texture && cache.findBrdf(brdf, first) == texture,
        "IBL products were unavailable to their own recording batch");
    require(!cache.findEnvironment(environment, next).irradiance && !cache.findBrdf(brdf, next),
        "unsubmitted IBL products leaked to another batch");
    first->submitted = true;
    require(cache.findEnvironment(environment, next).irradiance == texture && cache.findBrdf(brdf, next) == texture,
        "submitted IBL products could not be reused in a later batch");
}

template<class BeginFrame, class EndFrame, class ReadPixel>
void verifyIblCache(realtimerenderingengine::RenderContext& context, const char* backend,
    BeginFrame beginFrame, EndFrame endFrame, ReadPixel readPixel) {
    using namespace realtimerenderingengine;
    verifyIblSubmissionLifetime();
    IncludeSources files(backend);
    const auto writeColor = [&](const char* path, glm::vec3 color) {
        writeRadianceHdr(files, path, 16, 8, [=](int, int) { return color; });
    };
    const glm::vec3 red(2.f, .0625f, .125f), blue(.125f, .0625f, 1.5f), green(.0625f, 1.75f, .125f);
    writeColor("red.hdr", red);
    writeColor("alias.hdr", red);
    writeColor("blue.hdr", blue);

    AssetManager assets(context, ".");
    Scene scene("IBL cache linear HDR");
    MeshAsset mesh;
    mesh.name = "Diffuse IBL probe";
    mesh.hasNormals = true;
    for (const auto& position : {glm::vec3(-1, -1, 0), glm::vec3(1, -1, 0), glm::vec3(1, 1, 0), glm::vec3(-1, 1, 0)}) {
        MeshVertex vertex{};
        vertex.position = position;
        vertex.normal = {0, 0, 1};
        mesh.vertices.push_back(vertex);
        mesh.localBounds.encapsulate(vertex.position);
    }
    mesh.indices = {0, 1, 2, 0, 2, 3};
    auto material = std::make_shared<MaterialAsset>();
    material->material.workflow = MaterialWorkflow::MetallicRoughness;
    material->material.diffuseColor = glm::vec3(.7f);
    material->material.roughness = .65f;
    material->material.metallic = 0.f;
    material->material.ambientColor = glm::vec3(.05f);
    auto instance = Mesh::fromAsset(assets.loadProceduralMesh("tests:ibl-cache", mesh));
    require(instance != nullptr, "IBL cache probe upload failed");
    instance->publishSourceMaterial(material);
    auto node = std::make_unique<SceneNode>("Diffuse IBL probe");
    node->addMesh(std::move(instance));
    require(scene.attach(std::move(node)), "IBL cache probe attachment failed");

    const Camera camera({0, 0, 2});
    constexpr int size = 33;
    Renderer renderer(context, assets);
    Renderer secondView(context, assets);
    renderer.resize(size, size);
    secondView.resize(size, size);
    const auto capture = [&](Renderer& view, const char* path) {
        scene.setEnvironmentHdrPath(path ? (files.root / path).generic_string() : std::string{});
        beginFrame();
        const auto frame = view.renderFrame(scene, camera);
        endFrame();
        require(frame.color && view.getLastRenderGraphStats().failedPassCount == 0, "IBL fixture did not publish scene HDR");
        return glm::vec3(readPixel(*frame.color, size / 2, size / 2));
    };
    const auto expectBakes = [&](std::size_t environment, std::size_t lut) {
        const auto stats = assets.iblCache().stats();
        require(stats.environmentBakes == environment && stats.brdfBakes == lut, "IBL environment or BRDF bake count differed");
    };
    const auto ambient = capture(renderer, nullptr);
    const auto firstPath = (files.root / "red.hdr").generic_string();
    const auto original = assets.readEnvironmentSource(firstPath);
    // 用 stb_image 的实际分配器触发一次内存不足，随后提交同一份已读入的 HDR 字节。
    testing::failNextStbAllocation();
    require(glm::length(capture(renderer, "red.hdr") - ambient) < .002f &&
        !assets.readEnvironmentSource(firstPath).decodeRejected, "transient HDR allocation failure was treated as corrupt input");
    expectBakes(0, 0);
    const auto first = capture(renderer, "red.hdr");
    require(first.r > ambient.r + .5f && first.r > first.b + .5f && assets.readEnvironmentSource(firstPath).bytes == original.bytes,
        "retrying unchanged HDR bytes did not restore red lighting after allocation failure");
    expectBakes(1, 1);
    std::cout << backend << " IBL cache: real decode allocation failure stayed retryable with unchanged HDR bytes\n";
    const auto alias = capture(secondView, "alias.hdr");
    require(glm::length(alias - first) < .002f, "equivalent HDR bytes changed when used by another renderer");
    expectBakes(1, 1);
    const auto second = capture(renderer, "blue.hdr");
    require(second.b > ambient.b + .5f && second.b > second.r + .5f, "second HDR did not replace the lighting");
    expectBakes(2, 1);
    require(glm::length(capture(renderer, "red.hdr") - first) < .002f, "revisited HDR did not restore its baked lighting");
    expectBakes(2, 1);

    const auto redPath = files.root / "red.hdr";
    const auto originalTime = std::filesystem::last_write_time(redPath);
    writeColor("red.hdr", green);
    std::filesystem::last_write_time(redPath, originalTime + std::chrono::seconds(2));
    const auto changed = capture(renderer, "red.hdr");
    require(changed.g > ambient.g + .5f && changed.g > changed.r + .5f, "changed HDR bytes at the same path were ignored");
    expectBakes(3, 1);
    require(glm::length(capture(renderer, "missing.hdr") - ambient) < .002f &&
        glm::length(capture(renderer, "red.hdr") - changed) < .002f, "missing HDR retained prior lighting or lost a valid cache entry");
    expectBakes(3, 1);

    files.write("broken.hdr", "corrupt HDR bytes");
    const auto brokenPath = (files.root / "broken.hdr").generic_string();
    require(glm::length(capture(renderer, "broken.hdr") - ambient) < .002f &&
        assets.readEnvironmentSource(brokenPath).decodeRejected, "corrupt HDR snapshot was not rejected after decoding");
    const auto rejected = assets.readEnvironmentSource(brokenPath);
    require(glm::length(capture(renderer, "broken.hdr") - ambient) < .002f &&
        glm::length(capture(renderer, "broken.hdr") - ambient) < .002f &&
        assets.readEnvironmentSource(brokenPath).bytes == rejected.bytes,
        "repeated corrupt HDR frames changed the cached rejection or lost ambient shading");
    writeColor("broken.hdr", green);
    require(glm::length(capture(renderer, "broken.hdr") - changed) < .002f &&
        !assets.readEnvironmentSource(brokenPath).decodeRejected, "replacing a corrupt HDR did not restore environment shading");
    expectBakes(3, 1);
    std::cout << backend << " IBL cache: corrupt snapshot stayed disabled across three frames and recovered after replacement\n";

    const auto refreshProgram = [&](const char* name, const char* vertexPath, const char* fragmentPath, const char* replacement = nullptr) {
        auto& shaders = assets.getShaderLibrary();
        const auto shader = shaders.getPassStrict(ShaderHandle(std::string(ShaderLibrary::IBLShaderName()) + "/" + name),
            ShaderPassType::Forward);
        require(shader != nullptr, "IBL shader was unavailable for revision testing");
        const auto read = [](const char* path) {
            std::ifstream file(path, std::ios::binary);
            require(static_cast<bool>(file), "IBL source could not be read");
            return std::string(std::istreambuf_iterator<char>(file), {});
        };
        const auto vertex = read(vertexPath);
        const auto fragment = replacement ? std::string(replacement) :
            read(fragmentPath) + "\n// 重新发布等价程序，单独验证真实程序版本变化。\n";
        const auto oldRevision = shader->programRevision();
        require(shader->compileAndReplace(vertex.c_str(), fragment.c_str()) && shader->programRevision() != oldRevision,
            "IBL shader revision did not advance");
    };
    refreshProgram("irradiance", "resources/shaders/ibl_cubemap.vert", "resources/shaders/ibl_irradiance.frag");
    require(glm::length(capture(renderer, "red.hdr") - changed) < .002f, "environment shader revision changed equivalent output");
    expectBakes(4, 1);
    refreshProgram("brdf-lut", "resources/shaders/ibl_brdf.vert", "resources/shaders/ibl_brdf.frag");
    require(glm::length(capture(renderer, "red.hdr") - changed) < .002f, "BRDF shader revision changed equivalent output");
    expectBakes(4, 2);

    IBLEnvironmentKey sampling, differentSampling;
    differentSampling.textures[2].mipLevels = 3;
    require(!(sampling == differentSampling), "IBL key ignored the prefilter mip count");
    differentSampling = sampling;
    differentSampling.sourceSampler.minFilter = TexelFilter::Nearest;
    require(!(sampling == differentSampling), "IBL key ignored source sampling");
    std::cout << backend << " IBL cache: environment/BRDF bakes=4/2, RGB probes "
              << first.r << '/' << second.b << '/' << changed.g << ", alias across renderers reused both textures\n";

    if (context.backend() == RenderBackend::Vulkan && context.maxFragmentStorageBuffers()) {
        // 有效的片元程序读取烘焙阶段没有准备的 SSBO，由真实 Vulkan 绘制校验拒绝。
        constexpr auto badBrdf = R"glsl(#version 430 core
layout(location = 0) out vec2 FragColor;
in vec2 TexCoords;
layout(std430, binding = 0) readonly buffer Unbound { vec2 value; } inputValues;
void main() { FragColor = TexCoords + inputValues.value; }
)glsl";
        refreshProgram("brdf-lut", "resources/shaders/ibl_brdf.vert", "resources/shaders/ibl_brdf.frag", badBrdf);
        require(glm::length(capture(renderer, "red.hdr") - ambient) < .002f,
            "BRDF draw failure lost scene HDR or retained failed IBL lighting");
        expectBakes(4, 2);
        refreshProgram("brdf-lut", "resources/shaders/ibl_brdf.vert", "resources/shaders/ibl_brdf.frag");
        require(glm::length(capture(renderer, "red.hdr") - changed) < .002f, "restoring BRDF shader did not restore baked lighting");
        expectBakes(4, 3);
        std::cout << backend << " IBL cache: incompatible BRDF draw retained ambient HDR and restored the LUT on retry\n";
    }

    // 旧环境入口也支持普通图像转浮点。这里写入 8×8、无压缩的 24 位 BGR TGA。
    std::string tga(18, '\0');
    tga[2] = 2;
    tga[12] = tga[14] = 8;
    tga[16] = 24;
    tga[17] = 32;
    for (int index = 0; index < 64; ++index) tga.append({char(24), static_cast<char>(230), char(48)});
    files.write("legacy.tga", tga);
    const auto legacyPath = (files.root / "legacy.tga").generic_string();
    const auto legacy = assets.readEnvironmentSource(legacyPath);
    const auto beforeLegacy = assets.iblCache().stats();
    testing::failNextStbAllocation();
    require(glm::length(capture(renderer, "legacy.tga") - ambient) < .002f && !assets.readEnvironmentSource(legacyPath).decodeRejected,
        "legacy image allocation failure was treated as corrupt input");
    expectBakes(beforeLegacy.environmentBakes, beforeLegacy.brdfBakes);
    const auto legacyLit = capture(renderer, "legacy.tga");
    require(legacyLit.g > ambient.g + .2f && legacyLit.g > legacyLit.r + .2f &&
        assets.readEnvironmentSource(legacyPath).bytes == legacy.bytes, "retrying unchanged TGA bytes did not restore environment lighting");
    expectBakes(beforeLegacy.environmentBakes + 1, beforeLegacy.brdfBakes);
    std::cout << backend << " IBL cache: legacy TGA allocation failure also restored lighting with unchanged bytes\n";
    // 纯黑非金属没有漫反射。常量环境下除去入射辐亮度，剩下的就是方向半球镜面反射率。
    auto& probe = *scene.getRootChildren().front();
    auto& surface = *probe.getMeshes().front();
    require(surface.setMaterialOverride("baseColor", glm::vec3(0.f)) && surface.setMaterialOverride("roughness", .1f),
        "IBL specular probe setup failed");
    const float normal = capture(renderer, "blue.hdr").b / blue.b;
    probe.getTransform().setLocalRotation({0.f, glm::degrees(std::acos(.2f)), 0.f});
    const float grazing = capture(renderer, "blue.hdr").b / blue.b;
    std::cout << backend << " IBL dielectric response: normal=" << normal << ", grazing=" << grazing << '\n';
    // F0 为 0.04，粗糙度 0.1 时，对 GGX 分布积分 Schlick 菲涅耳，N·V 为 0.2 时约为 0.339。
    require(std::abs(normal - .04f) < .003f && std::abs(grazing - .339f) < .012f,
        "IBL dielectric specular differs from integrated Fresnel");

    // 清漆用视角菲涅耳在底层与清漆 BRDF 之间分配能量。该方向下权重为 0.35457，
    // 粗糙度 0.4 对应的积分可见性 A+B 约 0.679，故独立增量约 0.241。
    require(surface.setMaterialOverride("clearcoat", 1.f) && surface.setMaterialOverride("clearcoatRoughness", .4f),
        "grazing clearcoat probe setup failed");
    const float layered = capture(renderer, "blue.hdr").b / blue.b;
    require(std::abs(layered - (grazing * (1.f - .35457f) + .24073f)) < .012f, "clearcoat mixed Fresnel twice");

    // 正视黑色金属时只应看到无色清漆，改变底层粗糙度不应改变清漆的正视峰值。
    probe.getTransform().setLocalRotation(glm::vec3(0.f));
    require(surface.setMaterialOverride("metallic", 1.f) &&
        surface.setMaterialOverride("clearcoatRoughness", .1f), "clearcoat probe setup failed");
    const auto coat = capture(renderer, "blue.hdr");
    require(glm::length(coat / blue - glm::vec3(.04f)) < .003f, "clearcoat IBL lost the neutral dielectric response");
    auto& sun = scene.addDirectionalLight({0, 0, -1}, glm::vec3(1.f), 1.f).getLight();
    require(sun &&
        surface.setMaterialOverride("clearcoatRoughness", .4f), "clearcoat direct light setup failed");
    // 正入射时 G=1，D=1/(π·r⁴)，剩余 F/4。半覆盖时仅传递一半清漆高光。
    const float expected = .04f / (4.f * 3.14159265f * .4f * .4f * .4f * .4f);
    const auto full = capture(renderer, nullptr);
    require(glm::length(full - glm::vec3(expected)) < .002f &&
        surface.setMaterialOverride("roughness", .85f) && surface.setMaterialOverride("clearcoat", .5f) &&
        glm::length(capture(renderer, nullptr) - full * .5f) < .002f, "clearcoat direct lighting or layer weight changed");
    std::cout << backend << " clearcoat IBL=" << coat.b / blue.b << ", direct=" << full.r << '\n';

    // 模拟平顶草坡的边缘。几何面向相机，平滑法线比几何法线多倾斜 20°，跨过视线切平面。
    scene.detach(&probe);
    const float tilt = glm::radians(20.f);
    for (auto& vertex : mesh.vertices) vertex.normal = {std::sin(tilt), 0.f, std::cos(tilt)};
    auto slope = Mesh::fromAsset(assets.loadProceduralMesh("tests:grazing-slope", mesh));
    require(slope != nullptr, "grazing slope upload failed");
    slope->publishSourceMaterial(material);
    auto hill = std::make_unique<SceneNode>("Grazing slope");
    hill->getTransform().setLocalRotation({0.f, 75.f, 0.f});
    hill->addMesh(std::move(slope));
    require(scene.attach(std::move(hill)), "grazing slope attachment failed");
    // 单独测量 BRDF，排除阴影图采样与偏移的影响。
    sun->castShadows = false;
    sun->direction = {1.f, 0.f, 0.f};
    const auto unlit = capture(renderer, nullptr);
    sun->direction = {-1.f, 0.f, 0.f};
    const auto sideLight = capture(renderer, nullptr) - unlit;
    // N·V < 0 时不产生镜面项，侧光仍有 N·L = sin(95°) 的漫反射。V 与 L 垂直。
    const float fresnel = .04f + .96f * std::pow(1.f - std::sqrt(.5f), 5.f);
    const float diffuse = .7f * (1.f - fresnel) * std::sin(glm::radians(95.f)) / 3.14159265f;
    std::cout << backend << " grazing direct diffuse=" << sideLight.r << ", expected=" << diffuse << ", unlit=" << unlit.r << '\n';
    require(glm::length(sideLight - glm::vec3(diffuse)) < .003f, "grazing shading normal extinguished direct diffuse");
}

} // 命名空间 shader_test 结束
