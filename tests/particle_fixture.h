#pragma once
#include "mesh_upload_fixture.h"
#include <Application/ProjectDocument.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/RHI/OpenGL/OpenGLRenderContext.h>
#include <Engine/Scene/Scene.h>
#include <filesystem>
#include <limits>
#include <Engine/Assets/AssetIdentity.h>
#include <iostream>
#include <stdexcept>

namespace particle_test {
using namespace realtimerenderingengine;

inline void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

struct Context : OpenGLRenderContext {
    unsigned calls = 0, records = 0;
    bool drawInstanceStream(const Geometry& geometry, const VertexLayout& layout, const void* bytes,
        size_t length, std::uint32_t count) override {
        const auto draw = [&](const VertexLayout& format, size_t size) {
            return OpenGLRenderContext::drawInstanceStream(geometry, format, bytes, size, count);
        };
        auto overlapping = layout;
        overlapping.attributes.front().location = 0;
        check(!draw(overlapping, length) && !draw(layout, length - 1), "invalid instance stream submitted");
        ++calls;
        records += count;
        return draw(layout, length);
    }
};

inline void verifyWeather(AssetManager& assets) {
    Scene scene("Weather");
    ProjectDocument doc(scene, assets, "weather");
    const auto group = doc.createGroup("Rain");
    const auto rain = doc.createGroup("Drizzle", WeatherKind::Rain);
    const auto fog = doc.createGroup("Mist", WeatherKind::Fog);
    check(group && rain && fog && !doc.createGroup("Invalid", WeatherKind(77)), "invalid weather group");
    check(doc.reparent({rain, fog}, group, ProjectDocument::Keep::Local), "could not group weather");
    const auto hide = [&](SceneNode::Id id) { return doc.transforms().setVisible(*scene.findNode(id), false); };
    check(hide(group) && !doc.visibleWeather().hasAtmosphere(), "hidden parent leaked weather");
    check(doc.history().undo(scene) && doc.visibleWeather().has(WeatherKind::Rain), "parent undo lost rain");
    const auto copy = doc.duplicateObject(rain);
    check(copy && doc.nodeEffect(copy)->weather == WeatherKind::Rain, "weather type lost on duplication");
    const auto budget = doc.visibleWeather().particleBudget();
    check(hide(copy) && budget && budget == doc.visibleWeather().particleBudget(), "duplicate rain doubled density");
    check(hide(rain) && !doc.visibleWeather().particleBudget() && doc.visibleWeather().has(WeatherKind::Fog),
        "fog-only state generated precipitation");
    const auto wind = doc.createGroup("Gale", WeatherKind::Wind);
    check(wind && doc.createGroup("Ice", WeatherKind::Hail) && doc.createGroup("Snow", WeatherKind::Snow) &&
        doc.editWeather(wind, {.67f}),
        "weather layers missing");
    const auto file = std::filesystem::path("logs/material-regression") / (newPersistentId() + ".renderproj");
    check(doc.save(file), "weather save failed");
    Scene other("Weather");
    ProjectDocument opened(other, assets, "weather");
    check(opened.open(file), "weather reopen failed");
    const auto weather = opened.visibleWeather();
    check(weather.strength(WeatherKind::Wind) == .67f && !weather.has(WeatherKind::Rain) && weather.has(WeatherKind::Snow) && weather.has(WeatherKind::Hail) &&
        weather.has(WeatherKind::Wind) && weather.has(WeatherKind::Fog), "weather visibility changed on disk");
    std::filesystem::remove(file);

    const glm::vec3 eye(20, 6, 48);
    opened.sampleParticles(12., eye);
    const auto first = other.billboards();
    check(first && !first->empty() && first->size() <= weather.particleBudget() && first->front().atlas,
        "weather atlas or budget failed");
    opened.sampleParticles(12., eye + glm::vec3(.01f, 0, 0));
    const auto& p = first->front();
    const auto& nearby = *other.billboards();
    check(std::any_of(nearby.begin(), nearby.end(), [&](const Billboard& n) {
        return glm::distance(p.center, n.center) < .0001f;
    }), "particles stuck to camera");
    Scene drops("Drops");
    ProjectDocument drizzle(drops, assets, "drizzle");
    const auto streaks = drizzle.createGroup("Streaks", WeatherKind::Rain);
    check(streaks && !drizzle.sampleParticles(2., eye).hasAtmosphere(), "rain forced a change of sky");
    const auto vertical = drops.billboards()->front().velocity;
    const auto amount = drops.billboards()->size();
    check(drizzle.createGroup("Wind", WeatherKind::Wind) != 0, "missing wind");
    drizzle.sampleParticles(2., eye);
    check(drops.billboards()->front().velocity.x > vertical.x * 3.f, "wind did not deflect rain");
    check(drizzle.editWeather(streaks, {.3f, .6f, .9f}) && !drizzle.editWeather(streaks, {-1.f}),
        "weather strength range not checked");
    drizzle.sampleParticles(2., eye);
    check(drops.billboards()->size() < amount / 2 && drizzle.history().undo(drops) &&
        drizzle.nodeEffect(streaks)->controls.strength == 1.f, "weather strength did not apply or undo");
    check(drizzle.transforms().setVisible(*drops.findNode(streaks), false), "could not hide precipitation");
    drizzle.sampleParticles(2., eye);
    check(!drops.billboards(), "hidden weather retained particles");
}

inline void verifyDocument(AssetManager& assets) {
    Scene scene("Spray");
    ProjectDocument doc(scene, assets, "spray");
    ParticleEmitter e;
    e.rate = 64.f;
    e.shape = EmissionShape::Cone;
    e.velocity = {0, 3, 0};
    e.gravity = {0, -9.8f, 0};
    e.alignment = BillboardAlignment::Velocity;
    const auto id = doc.createEmitter("Spray", {}, e);
    check(id != 0, "emitter creation failed");
    doc.sampleParticles(2.125);
    auto first = scene.billboards();
    check(first && first->size() == 128, "wrong live count");
    const auto center = first->at(31).center;
    doc.sampleParticles(2.375);
    check(center != scene.billboards()->at(31).center && first->at(31).center == center, "particle snapshot mutated");
    doc.sampleParticles(2.125);
    check(center == scene.billboards()->at(31).center, "particle replay not deterministic");
    auto invalid = e;
    invalid.rate = 16384.f;
    check(!doc.editEmitter(id, invalid) && doc.nodeEffect(id)->emitter->settings.rate == 64.f, "budget overflow accepted");
    invalid.rate = std::numeric_limits<float>::quiet_NaN();
    check(!doc.editEmitter(id, invalid) && doc.history().undo(scene), "invalid emitter edit or undo");
    doc.sampleParticles(2.125);
    check(!scene.billboards() && doc.history().redo(scene), "emitter undo/redo failed");
    doc.sampleParticles(2.125);
    check(scene.billboards()->at(31).center == center, "redo lost particle state");
    const auto parent = doc.createGroup("Parent");
    check(parent && doc.reparent({id}, parent, ProjectDocument::Keep::Local), "could not parent emitter");
    scene.findNode(parent)->getTransform().setLocalPosition({3, 0, 0});
    doc.sampleParticles(2.125);
    check(scene.billboards()->at(31).center == center + glm::vec3(3,0,0), "emitter ignored parent transform");
    check(doc.transforms().setVisible(*scene.findNode(parent), false), "could not hide effect");
    doc.sampleParticles(2.125);
    check(!scene.billboards() && doc.history().undo(scene), "hidden emitter retained instances");
    scene.findNode(parent)->getTransform().setLocalPosition({});
    e.grid = {2, 2};
    e.atlasPath = "resources/textures/wood.png";
    check(doc.editEmitter(id, e), "atlas edit rejected");
    doc.sampleParticles(2.125);
    check(scene.billboards()->at(64).atlas &&
        scene.billboards()->at(64).uvRect == glm::vec4(0.f, .5f, .5f, .5f), "flipbook frame mismatch");
    const auto file = std::filesystem::path("logs/material-regression") / (newPersistentId() + ".renderproj");
    check(doc.save(file), "emitter save failed");
    Scene other("Spray");
    ProjectDocument opened(other, assets, "spray");
    check(opened.open(file), "emitter reopen failed");
    opened.sampleParticles(2.125);
    check(other.billboards() && other.billboards()->at(31).center == center &&
        other.billboards()->at(64).atlas == scene.billboards()->at(64).atlas, "emitter changed on disk");
    std::filesystem::remove(file);
}

template<class Read>
void verify(Read read) {
    Context ctx;
    ctx.windowsWidth = ctx.windowsHeight = 65;
    AssetManager assets(ctx, ".");
    verifyDocument(assets);
    verifyWeather(assets);
    Renderer renderer(ctx, assets);
    Camera camera({0, 0, 3});
    MeshAsset mesh;
    mesh.hasNormals = true;
    for (glm::vec3 p : {glm::vec3(-4,-4,0), glm::vec3(4,-4,0), glm::vec3(0,4,0)}) {
        MeshVertex vertex{};
        vertex.position = p;
        vertex.normal = {0, 0, 1};
        mesh.vertices.push_back(vertex);
        mesh.localBounds.encapsulate(p);
    }
    mesh.indices = {0, 1, 2};
    RenderFrameInput input;
    input.historyKey = 42;
    auto& plane = input.instances.emplace_back();
    plane.meshResource = mesh_test::upload(assets, "test:particle-wall", mesh);
    plane.materialAsset = std::make_shared<MaterialAsset>();
    plane.localBounds = mesh.localBounds;
    plane.key = InstanceKey{1, 1};
    RenderFrameOptions options;
    options.bloom.enabled = false;
    const auto draw = [&](Billboards sprites) {
        ctx.calls = ctx.records = 0;
        input.billboards = std::make_shared<Billboards>(std::move(sprites));
        return renderer.renderFrame(input, camera, options);
    };
    const auto center = [&](const Texture2D* texture) {
        return glm::vec3(read(ctx, texture)[32 * 65 + 32]);
    };
    const auto baseline = center(draw({}).color);
    check(ctx.calls == 0, "empty particle draw");
    Billboard red;
    red.blend = BillboardBlend::Additive;
    red.center.z = -1.f;
    red.color = {1, 0, 0, 1};
    check(center(draw({red}).color) == baseline, "particle visible behind wall");
    red.center.z = .1f;
    red.softness = .2f;
    const auto delta = center(draw({red}).color) - baseline;
    check(std::abs(delta.r - .5f) < .005f, "soft particle depth fade incorrect");
    red.center.z = 1.f;
    red.color.r = .01f;
    const auto sum = center(draw(Billboards(100, red)).color) - baseline;
    check(std::abs(sum.r - 1.f) < .005f && ctx.calls == 1 && ctx.records == 100, "particle batch split");
    // 红光中心距相机两米，消光取 ln(2)/2，底图扣除后只应留下半数加法亮度。
    options.analyticFog.enabled = true;
    options.analyticFog.extinction = .34657359f;
    const auto fogged = center(draw({}).color);
    const auto attenuated = center(draw(Billboards(100, red)).color) - fogged;
    check(std::abs(attenuated.r - .5f) < .006f && std::abs(attenuated.g) < .003f,
        "additive particles bypassed fog or added scattering twice");
    options.analyticFog = {};
    auto textured = red;
    textured.atlas = assets.loadTexture2D("resources/textures/wood.png", true);
    textured.color = glm::vec4(1.f);
    const auto sampled = center(draw({textured}).color) - baseline;
    check(textured.atlas && sampled.r > 0.f && sampled.r < 1.f && sampled.r != sampled.b, "atlas not sampled");
    red.blend = BillboardBlend::Alpha;
    red.color = {1, 0, 0, .5f};
    auto green = red;
    green.color = {0, 1, 0, .5f};
    green.center.z = .5f;
    const auto sorted = center(draw({red, green}).color) - .25f * baseline;
    check(glm::length(sorted - glm::vec3(.5f, .25f, 0)) < .005f, "incorrect alpha order");

    red.blend = BillboardBlend::Additive;
    red.color = {3, 0, 0, 1};
    options.bloom.enabled = true;
    check(center(draw({red}).color).r > baseline.r + 3.f, "missing particle bloom");
    options.bloom.enabled = false;
    options.sceneSamples = 4;
    check(center(draw({red}).color).r > baseline.r + 2.99f, "MSAA lost particles");
    options.sceneSamples = 1;
    options.ssaa.scale = SsaaScale::Double;
    check(center(draw({red}).color).r > baseline.r + 2.99f, "SSAA lost particles");
    options.ssaa.scale = SsaaScale::Off;
    for (const auto mode : {UpscalerMode::NativeTaa, UpscalerMode::Taau}) {
        options.upscaler = mode;
        options.renderScale = mode == UpscalerMode::Taau ? .67f : 1.f;
        draw({});
        const auto frame = draw({red});
        check(frame.temporalResolvedHistory && frame.appliedUpscaler == mode &&
            center(frame.color).r - center(frame.temporalResolvedHistory).r > 2.99f, "particle leaked into history");
        check(std::abs(center(draw({}).color).r - baseline.r) < .005f, "particle trail after removal");
    }
    std::cout << "Particle stream: 100 in one draw, soft depth=" << delta.r
              << ", alpha=" << sorted.r << "/" << sorted.g << ", history isolated\n";
}
} // 粒子回归测试
