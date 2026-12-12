#pragma once

#include <Engine/Assets/AssetManager.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Assets/MeshResource.h>
#include <Engine/Renderer/RenderTarget.h>
#include <Engine/RHI/RenderContext.h>
#include <Engine/RHI/Shader.h>
#include <Engine/RHI/ShaderLayout.h>
#include "animation_accessors_fixture.h"
#include "compute_buffer_fixture.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <stdexcept>

namespace shader_test {

inline void verifyVariantPruning(realtimerenderingengine::RenderContext& context) {
    using namespace realtimerenderingengine;
    using compute_test::require;
    ShaderLibrary shaders(context);
    shaders.setRootPath(".");
    const ShaderHandle plain(ShaderLibrary::DefaultLitShaderName());
    const ShaderHandle mapped(ShaderLibrary::DefaultLitShaderName(), {"MATERIAL_NORMAL_MAP"});
    const auto motion = shaders.getRigidVelocityVariant(plain);
    require(motion && shaders.getRigidVelocityVariant(mapped) == motion, "unused normal map created a velocity variant");
    const auto surface = shaders.getSurfaceVariant(plain, SurfaceShaderVariant::NormalRoughness);
    const auto mappedSurface = shaders.getSurfaceVariant(mapped, SurfaceShaderVariant::NormalRoughness);
    require(surface && mappedSurface && surface != mappedSurface, "normal roughness lost its active normal map variant");
    const auto customMotion = shaders.getRigidVelocityVariant(ShaderHandle(mapped.name, {"HOST_CUSTOM_FEATURE 1", "MATERIAL_NORMAL_MAP"}));
    require(customMotion && customMotion != motion, "velocity pruning discarded an undeclared host feature");
    std::cout << "Default lit variants: shared velocity program, distinct normal roughness and host variant\n";
}

inline void verifyProgramLayout(realtimerenderingengine::RenderContext& context, const char* backend) {
    using namespace realtimerenderingengine;
    using compute_test::require;
    const char* vertex = R"glsl(#version 420 core
layout(location = 0) in vec2 position;
layout(location = 3) in vec2 uv;
layout(location = 0) out vec2 texCoord;
layout(std140, binding = 0) uniform View {
    mat4 projection;
    vec4 eye;
};
layout(std140, binding = 1) uniform Draw {
    mat4 model;
    vec4 detail[2];
};
void main() {
    texCoord = uv + detail[0].xy + detail[1].xy;
    gl_Position = projection * model * vec4(position + eye.xy, 0.0, 1.0);
}
)glsl";
    const char* fragment = R"glsl(#version 420 core
layout(location = 0) in vec2 texCoord;
layout(location = 0) out vec4 color;
layout(std140, binding = 2) uniform Material {
    vec4 tint;
    float strength;
};
layout(binding = 3) uniform sampler2D albedo;
void main() { color = texture(albedo, texCoord) * tint * strength * 0.5; }
)glsl";
    auto shader = context.createShader("tests/graphics-layout");
    require(shader && shader->compileAndReplace(vertex, fragment), "could not create the reflected graphics program");
    const auto checkedLayout = [&]() -> const ShaderProgramLayout& {
        const auto* layout = shader->programLayout();
        require(layout && layout->signature != 0 && layout->stages ==
            (shaderStageMask(GraphicsShaderStage::Vertex) | shaderStageMask(GraphicsShaderStage::Fragment)),
            "linked graphics stages or layout signature missing");
        return *layout;
    };
    const auto block = [&](ShaderParameterScope scope, GraphicsShaderStage stage) -> const ShaderBlockLayout& {
        const auto& layout = checkedLayout();
        const auto found = std::find_if(layout.blocks.begin(), layout.blocks.end(),
            [scope](const auto& row) { return row.scope == scope; });
        require(found != layout.blocks.end() && found->stages == shaderStageMask(stage), "uniform block or its stage missing");
        return *found;
    };
    const auto member = [&](const ShaderBlockLayout& blockLayout, std::string_view name) -> const ShaderMemberLayout& {
        const auto found = std::find_if(blockLayout.members.begin(), blockLayout.members.end(), [name](const auto& row) {
            // OpenGL 用首元素名报告活动数组，Vulkan 从 SPIR-V 取数组声明名。
            return row.name == name || (row.arrayCount > 1 && row.name == std::string(name) + "[0]");
        });
        require(found != blockLayout.members.end(), "uniform block member missing");
        return *found;
    };
    const auto& layout = checkedLayout();
    const auto originalSignature = layout.signature;
    const auto& view = block(ShaderParameterScope::View, GraphicsShaderStage::Vertex);
    const auto& draw = block(ShaderParameterScope::Draw, GraphicsShaderStage::Vertex);
    const auto& material = block(ShaderParameterScope::Material, GraphicsShaderStage::Fragment);
    const auto& projection = member(view, "projection");
    const auto& detail = member(draw, "detail");
    // std140 的 mat4 占 64 字节，列步长为 16。两元素 vec4 数组的元素步长也为 16。
    require(view.name == "View" && view.byteSize >= 80 && projection.offset == 0 && projection.matrixStride == 16 &&
        projection.type.columns == 4 && !projection.rowMajor && member(view, "eye").offset == 64 &&
        draw.name == "Draw" && draw.byteSize >= 96 && detail.offset == 64 && detail.arrayCount == 2 && detail.arrayStride == 16 &&
        material.name == "Material" && material.byteSize >= 20 && member(material, "strength").offset == 16,
        "std140 block size, member offset or array stride is inconsistent");
    require(layout.samplers.size() == 1 && layout.samplers.front().name == "albedo" &&
        layout.samplers.front().kind == TextureKind::TwoD && layout.samplers.front().bindings.size() == 1,
        "active material sampler is missing");
    require(layout.vertexInputs.size() == 2 && layout.vertexInputs[0].name == "position" &&
        layout.vertexInputs[0].location == 0 && layout.vertexInputs[0].type.scalar == ShaderScalarType::Float &&
        layout.vertexInputs[0].type.components == 2 && layout.vertexInputs[1].name == "uv" && layout.vertexInputs[1].location == 3,
        "active vertex inputs are missing or unsorted");

    std::string updated(fragment);
    updated.replace(updated.find("0.5"), 3, "0.25");
    require(shader->compileAndReplace(vertex, updated.c_str()) && checkedLayout().signature == originalSignature,
        "code-only replacement changed the interface signature");
    updated.insert(updated.find("    vec4 tint;"), "    vec4 offsetColor;\n");
    updated.replace(updated.find(" * tint"), 7, " * (tint + offsetColor)");
    require(shader->compileAndReplace(vertex, updated.c_str()) && checkedLayout().signature != originalSignature &&
        member(block(ShaderParameterScope::Material, GraphicsShaderStage::Fragment), "strength").offset == 32,
        "successful layout change did not publish a new signature and offset");
    const auto updatedSignature = checkedLayout().signature;
    require(!shader->compileAndReplace(vertex, "#version 420 core\n#error Intentional reflection reload failure\n") &&
        shader->isValid() && checkedLayout().signature == updatedSignature,
        "failed replacement changed the published interface");
    if (context.backend() == RenderBackend::OpenGL) {
        std::string arrayFragment(fragment);
        const auto declaration = arrayFragment.find("layout(binding = 3) uniform sampler2D albedo;");
        arrayFragment.replace(declaration, std::string_view("layout(binding = 3) uniform sampler2D albedo;").size(),
            "uniform sampler2D albedo[2];");
        const auto sample = arrayFragment.find("texture(albedo, texCoord)");
        arrayFragment.replace(sample, std::string_view("texture(albedo, texCoord)").size(),
            "(texture(albedo[0], texCoord) + texture(albedo[1], texCoord))");
        require(shader->compileAndReplace(vertex, arrayFragment.c_str()) && checkedLayout().samplers.size() == 1 &&
            checkedLayout().samplers.front().bindings == std::vector<std::int32_t>{0, 0},
            "default sampler array units did not reflect two zero values");
        const auto unboundArraySignature = checkedLayout().signature;
        arrayFragment.insert(declaration, "layout(binding = 0) ");
        require(shader->compileAndReplace(vertex, arrayFragment.c_str()) &&
            checkedLayout().samplers.front().bindings == std::vector<std::int32_t>{0, 1} &&
            checkedLayout().signature != unboundArraySignature,
            "sampler array binding change did not change the reflected interface");
        std::cout << "OpenGL reflected sampler units: [0, 0] -> [0, 1]\n";
    }
    std::cout << backend << " graphics layout: View/Material/Draw, sampler and inputs, strength offset 16 -> 32\n";
}

template<class BeginDraw, class EndFrame, class Read>
void verifyGeometryClones(realtimerenderingengine::RenderContext& context, const char* backend,
    const std::vector<realtimerenderingengine::MeshVertex>& vertices, BeginDraw begin, EndFrame endFrame, Read read) {
    using namespace realtimerenderingengine;
    using compute_test::require;
    const auto draw = [&](const Geometry& geometry) {
        begin();
        context.drawIndexed(geometry, 0, 3);
        context.endRendering();
        endFrame();
    };
    for (auto type : {IndexType::UInt16, IndexType::UInt32}) {
        // 索引跳过顶点 0。若丢掉索引而按顶点顺序绘制，前 3 个点只构成一条线。
        std::vector<MeshVertex> data{vertices[0], vertices[0], vertices[1], vertices[2]};
        auto source = std::make_unique<MeshResource>(context, data, std::vector<unsigned>{1, 2, 3},
            false, true, false, false, type, true);
        require(source->isValid(), "geometry clone source unavailable");
        auto layout = source->layout();
        layout.attributes.push_back({5, 2, offsetof(MeshVertex, texCoords1)});
        data[1].texCoords.x += .5f;
        data[3].texCoords.y += 1.f;
        const auto& original = *source->geometry();
        auto wider = layout;
        wider.strideBytes += 4;
        require(!context.cloneGeometry(original, wider, {{0, 1, data.data()}}) &&
            !context.cloneGeometry(original, layout, {}) &&
            !context.cloneGeometry(original, layout, {{0, 0, data.data()}}) &&
            !context.cloneGeometry(original, layout, {{0, 1, nullptr}}) &&
            !context.cloneGeometry(original, layout, {{3, 2, data.data()}}) &&
            !context.cloneGeometry(original, layout, {{0, 2, data.data()}, {1, 1, &data[1]}}) &&
            !context.cloneGeometry(original, layout, {{0, 1, data.data()}, {1, 1, &data[1]}}) &&
            !context.cloneGeometry(original, layout, {{3, 1, &data[3]}, {0, 1, data.data()}}),
            "invalid geometry patches accepted");
        draw(original);
        require(glm::vec2(read(0)) == glm::vec2(.125f, .25f), "failed patches changed source geometry");

        // 屏幕中心在三角形三个顶点上的权重依次为 1/2、1/4、1/4。
        // 首次修改首尾两段且启用预留的 UV1，中间顶点必须沿用原缓冲内容。
        auto first = context.cloneGeometry(original, layout, {{0, 2, data.data()}, {3, 1, &data[3]}});
        require(first != nullptr, "disjoint vertex patches rejected");
        draw(*first);
        const glm::vec4 patched(.375f, .5f, .625f, .75f);
        const auto actual = read(0);
        std::cout << backend << " first clone UV " << actual.x << "/" << actual.y << "/" << actual.z << "/" << actual.w << "\n";
        require(glm::length(actual - patched) < .00001f, "disjoint patches or newly enabled UV1 missing");
        draw(original);
        source.reset();
        require(glm::vec2(read(0)) == glm::vec2(.125f, .25f), "clone overwrote its source");

        data[2].texCoords1.x += 1.f;
        auto second = context.cloneGeometry(*first, layout, {{2, 1, &data[2]}});
        require(second != nullptr, "second geometry clone failed");
        draw(*first);
        first.reset();
        require(glm::length(read(0) - patched) < .00001f, "second clone overwrote the first");
        draw(*second);
        require(glm::length(read(0) - glm::vec4(.375f, .5f, .875f, .75f)) < .00001f &&
            read(1) == glm::vec4(7, 257, 4099, 65535) &&
            glm::length(read(2) - glm::vec4(1, 32, 95, 127) / 255.f) < .00001f,
            "released geometry broke a later clone or its indexed attributes");
        std::cout << backend << " geometry clone " << (type == IndexType::UInt16 ? "UInt16" : "UInt32")
                  << ": invalid patches rejected, UV0 0.375/0.5, UV1 0.875/0.75 after source release\n";
    }
}

template<class BeginFrame, class EndFrame, class ReadPixel>
void verifyVertexFormats(realtimerenderingengine::RenderContext& context, const char* backend, BeginFrame beginFrame,
    EndFrame endFrame, ReadPixel readPixel) {
    using namespace realtimerenderingengine;
    using compute_test::require;
    auto shader = context.createShader("tests/vertex-formats");
    const char* vertex = R"glsl(#version 420 core
layout(location = 0) in vec3 position;
layout(location = 2) in vec2 uv0;
layout(location = 5) in vec2 uv1;
layout(location = 6) in uvec4 joints;
layout(location = 7) in vec4 weights;
layout(location = 0) out vec4 coords;
layout(location = 1) out vec4 jointValues;
layout(location = 2) out vec4 weightValues;
void main() {
    gl_Position = vec4(position, 1);
    coords = vec4(uv0, uv1);
    jointValues = vec4(joints);
    weightValues = weights;
}
)glsl";
    const char* fragment = R"glsl(#version 420 core
layout(location = 0) in vec4 coords;
layout(location = 1) in vec4 jointValues;
layout(location = 2) in vec4 weightValues;
layout(location = 0) out vec4 readUV;
layout(location = 1) out vec4 readJoints;
layout(location = 2) out vec4 readWeights;
void main() {
    readUV = coords;
    readJoints = jointValues;
    readWeights = weightValues;
}
)glsl";
    require(shader && shader->compileAndReplace(vertex, fragment), "mixed vertex formats could not compile");
    const auto* layout = shader->programLayout();
    require(layout && layout->vertexInputs.size() == 5 && layout->vertexInputs[3].location == 6 &&
        layout->vertexInputs[3].type.scalar == ShaderScalarType::UInt && layout->vertexInputs[3].type.components == 4 &&
        layout->vertexInputs[4].location == 7 && layout->vertexInputs[4].type.scalar == ShaderScalarType::Float,
        "joint and weight inputs lost their numeric types");

    std::vector<MeshVertex> vertices(3);
    vertices[0].position = {-1, -1, 0};
    vertices[1].position = {3, -1, 0};
    vertices[2].position = {-1, 3, 0};
    // 三个顶点的属性相同，中心读数应完全保留 16 位无符号关节，权重按各字节除以 255。
    for (auto& v : vertices) {
        v.texCoords = {.125f, .25f};
        v.texCoords1 = {.625f, .75f};
        v.joints = {7, 257, 4099, 65535};
        v.weights = {1, 32, 95, 127};
    }
    MeshResource mesh(context, vertices, {0, 1, 2}, false, true, false, true, IndexType::UInt16, true);
    RenderTargetDesc targetDesc;
    targetDesc.debugName = "tests/vertex-formats";
    // 奇数尺寸使像素 (4, 4) 的中心恰好对应 NDC 原点。
    targetDesc.width = targetDesc.height = 9;
    targetDesc.colors.resize(3);
    RenderTarget target(context, targetDesc);
    require(mesh.isValid() && target.isValid(), "mixed vertex fixture resources unavailable");
    const auto begin = [&] {
        beginFrame();
        require(context.beginRendering(target.framebuffer()), "vertex format test could not begin");
        DepthStencilState depth;
        depth.depthTest = depth.depthWrite = false;
        context.setDepthStencilState(depth);
        GraphicsPipeline pipeline;
        pipeline.shader = shader.get();
        pipeline.rasterizationState.cullMode = CullMode::None;
        context.bindPipeline(pipeline);
    };
    const auto read = [&](size_t i) { return readPixel(*target.colorTexture(i), 4, 4); };
    const auto check = [&](const glm::vec4& expectedWeights) {
        context.endRendering();
        endFrame();
        require(read(0) == glm::vec4(.125f, .25f, .625f, .75f) && read(1) == glm::vec4(7, 257, 4099, 65535) &&
            glm::length(read(2) - expectedWeights) < .00001f, "UV, integer joint or normalized weight fetch mismatch");
    };
    const auto normalized = glm::vec4(1, 32, 95, 127) / 255.f;
    begin();
    context.drawIndexed(*mesh.geometry(), 0, 3);
    check(normalized);
    verifyGeometryClones(context, backend, vertices, begin, endFrame, read);

    // 在相同步长、位置与偏移下只切换权重格式，检验管线缓存是否误用上次的顶点读取方式。
    struct Probe {
        MeshVertex vertex;
        std::array<float, 4> weights;
    };
    std::array<Probe, 3> probes{};
    for (size_t i = 0; i < probes.size(); ++i) {
        probes[i].vertex = vertices[i];
        probes[i].weights = {.125f, .25f, .5f, .125f};
    }
    GeometryDesc desc;
    desc.vertexCount = 3;
    desc.layout.strideBytes = sizeof(Probe);
    desc.layout.attributes = {{0, 3, offsetof(MeshVertex, position)}, {2, 2, offsetof(MeshVertex, texCoords)},
        {5, 2, offsetof(MeshVertex, texCoords1)}, {6, 4, offsetof(MeshVertex, joints), VertexFormat::UInt16},
        {7, 4, offsetof(Probe, weights)}};
    const auto floats = context.createGeometry(desc, probes.data());
    desc.layout.attributes.back().format = VertexFormat::UNorm8;
    for (auto& probe : probes)
        std::memcpy(probe.weights.data(), probe.vertex.weights.data(), probe.vertex.weights.size());
    const auto packed = context.createGeometry(desc, probes.data());
    require(floats && packed, "alternate weight formats rejected");
    for (const auto* geometry : {floats.get(), packed.get(), floats.get()}) {
        begin();
        context.draw(*geometry, 0, 3);
        check(geometry == packed.get() ? normalized : glm::vec4(.125f, .25f, .5f, .125f));
    }
    const auto rejectLayout = [&](VertexAttribute attribute) {
        auto invalid = desc;
        invalid.layout.attributes.back() = attribute;
        require(!context.createGeometry(invalid, probes.data()), "malformed compact attribute accepted");
    };
    rejectLayout({7, 3, 0, VertexFormat::UNorm8});
    rejectLayout({7, 2, 0, VertexFormat::UInt16});
    rejectLayout({7, 4, sizeof(Probe) - 4, VertexFormat::UInt16});
    rejectLayout({7, 4, 1, VertexFormat::UInt16});
    rejectLayout({6, 4, offsetof(Probe, weights), VertexFormat::UNorm8});

    const auto rejectDraw = [&] {
        const auto geometry = context.createGeometry(desc, probes.data());
        require(geometry != nullptr, "valid layout rejected before shader binding");
        begin();
        bool rejected = false;
        try { context.draw(*geometry, 0, 3); }
        catch (const std::invalid_argument&) { rejected = true; }
        context.endRendering();
        endFrame();
        require(rejected, "missing or floating input accepted for unsigned joints");
    };
    desc.layout.attributes[3] = {6, 4, offsetof(MeshVertex, tangent)};
    rejectDraw();
    desc.layout.attributes.erase(desc.layout.attributes.begin() + 3);
    rejectDraw();
    std::cout << backend << " UV0/UV1, UInt16 joints 7/257/4099/65535, weights Float32/UNorm8/Float32 verified\n";
}

template<class BeginFrame, class EndFrame, class ReadPixel>
void verifyImportedJointInputs(realtimerenderingengine::RenderContext& context, const char* backend,
    BeginFrame beginFrame, EndFrame endFrame, ReadPixel readPixel) {
    using namespace realtimerenderingengine;
    using compute_test::require;
    AssetManager assets(context, ".");
    const auto fixture = "tests/fixtures/two_joints_morph.gltf";
    const auto uploads = assets.getMeshResourceStats().uploadCount;
    const auto invalid = animation_test::writeRejectedAccessors(std::filesystem::path("logs/shader-layout") / newPersistentId(), fixture);
    for (const auto& path : invalid) {
        require(!assets.loadModelAsset(path.generic_string()) && assets.getMeshResourceStats().uploadCount == uploads,
            "rejected animation reached mesh upload or asset publication");
    }
    const auto model = assets.loadModelAsset(fixture);
    require(model && model->meshes.size() == 1 && model->meshes[0]->resource,
        "imported deformation mesh did not upload");
    const auto& mesh = *model->meshes[0]->resource;
    auto shader = context.createShader("tests/skinned-vertex-inputs");
    const char* vertex = R"glsl(#version 420 core
layout(location = 0) in vec3 position;
layout(location = 6) in uvec4 joints;
layout(location = 7) in vec4 weights;
layout(location = 0) out vec4 skinInputs;
void main() {
    gl_Position = vec4((position.xy - vec2(2, 0)) * 4 - 1, 0, 1);
    skinInputs = vec4(vec2(joints.xy), weights.xy);
}
)glsl";
    const char* fragment = R"glsl(#version 420 core
layout(location = 0) in vec4 skinInputs;
layout(location = 0) out vec4 color;
void main() { color = skinInputs; }
)glsl";
    require(shader && shader->compileAndReplace(vertex, fragment), "imported skin input shader failed to compile");
    RenderTargetDesc desc;
    desc.debugName = "tests/skinned-vertex-inputs";
    desc.width = desc.height = 9;
    desc.colors.resize(1);
    RenderTarget target(context, desc);
    require(target.isValid(), "imported skin input target unavailable");
    for (std::uint32_t face = 0; face < 2; ++face) {
        beginFrame();
        require(context.beginRendering(target.framebuffer()), "imported skin input draw did not begin");
        DepthStencilState depth;
        depth.depthTest = depth.depthWrite = false;
        context.setDepthStencilState(depth);
        GraphicsPipeline pipeline;
        pipeline.shader = shader.get();
        pipeline.rasterizationState.cullMode = CullMode::None;
        context.bindPipeline(pipeline);
        context.drawIndexed(*mesh.geometry(), face * 3, 3);
        context.endRendering();
        endFrame();
        // 两个源面分别由槽 0 和槽 1 的关节全权重控制。读回 255 字节归一化后的值 1。
        require(readPixel(*target.colorTexture(), 4, 4) == glm::vec4(float(face), 0.f, 1.f, 0.f),
            "imported integer joints or normalized weights changed on the device");
    }
    std::cout << backend << " imported vertex skin inputs: joint 0 / 1, normalized weight 1\n";
}

template<class BeginFrame, class EndFrame, class ReadPixel>
void verifyVertexInputArray(realtimerenderingengine::RenderContext& context, const char* backend, BeginFrame beginFrame,
    EndFrame endFrame, ReadPixel readPixel) {
    using namespace realtimerenderingengine;
    using compute_test::require;
    auto shader = context.createShader("tests/vertex-layout-array");
    const char* vertex = R"glsl(#version 420 core
layout(location = 0) in vec2 coordinates[2];
layout(location = 0) out float red;
void main() { gl_Position = vec4(coordinates[0], 0, 1); red = coordinates[1].x; }
)glsl";
    const char* fragment = R"glsl(#version 420 core
layout(location = 0) in float red;
layout(location = 0) out vec4 color;
void main() { color = vec4(red, 0, 0, 1); }
)glsl";
    const float vertices[] = {
        -1.f, -1.f, .375f, 0.f, .25f, 0.f,
         3.f, -1.f, .375f, 0.f, .25f, 0.f,
        -1.f,  3.f, .375f, 0.f, .25f, 0.f,
    };
    GeometryDesc geometryDesc;
    geometryDesc.vertexCount = 3;
    geometryDesc.layout.strideBytes = 6 * sizeof(float);
    geometryDesc.layout.attributes = {{0, 2, 0}, {1, 2, 2 * sizeof(float)}, {2, 2, 4 * sizeof(float)}};
    const auto geometry = context.createGeometry(geometryDesc, vertices);
    RenderTargetDesc targetDesc;
    targetDesc.debugName = "tests/vertex-layout-array";
    targetDesc.width = targetDesc.height = 8;
    targetDesc.colors.emplace_back();
    RenderTarget target(context, targetDesc);
    require(shader && geometry && target.isValid(), "vertex array draw resources could not be created");
    const auto check = [&](std::uint32_t count, float red) {
        const auto* layout = shader->programLayout();
        require(layout && layout->vertexInputs.size() == 1, "missing the reflected vertex array");
        const auto& input = layout->vertexInputs.front();
        require(input.arrayDimensions == std::vector<std::uint32_t>{count} && input.locationCount == count &&
            input.location == 0 && input.type.components == 2,
            "vertex array element count or location coverage is incorrect");
        beginFrame();
        require(context.beginRendering(target.framebuffer()), "vertex array test framebuffer could not begin");
        DepthStencilState depth;
        depth.depthTest = depth.depthWrite = false;
        context.setDepthStencilState(depth);
        GraphicsPipeline pipeline;
        pipeline.shader = shader.get();
        pipeline.rasterizationState.cullMode = CullMode::None;
        context.bindPipeline(pipeline);
        context.draw(*geometry, 0, 3);
        context.endRendering();
        endFrame();
        require(std::abs(readPixel(*target.colorTexture(), 4, 4).r - red) < .001f,
            "graphics draw did not fetch all occupied vertex attribute locations");
        return layout->signature;
    };
    require(shader->compileAndReplace(vertex, fragment), "two-element vertex array could not compile");
    const auto old = check(2, .375f);
    std::string updated(vertex);
    updated.replace(updated.find("coordinates[2]"), std::string_view("coordinates[2]").size(), "coordinates[3]");
    updated.insert(updated.find("coordinates[1].x") + std::string_view("coordinates[1].x").size(), " + coordinates[2].x");
    require(shader->compileAndReplace(updated.c_str(), fragment) && check(3, .625f) != old,
        "changing vertex input array length kept the old signature");
    {
        const auto revision = shader->programRevision();
        const auto valid = shader->programLayout()->signature;
        const char* integerVertex = R"glsl(#version 420 core
layout(location = 0) in ivec2 position;
layout(location = 0) out float red;
void main() { gl_Position = vec4(position, 0, 1); red = float(position.x); }
)glsl";
        require(!shader->compileAndReplace(integerVertex, fragment) && shader->programRevision() == revision &&
            shader->programLayout()->signature == valid && check(3, .625f) == valid,
            "unsupported signed input replaced the working vertex program");
        std::cout << backend << " rejected ivec2 replacement, previous revision and red 0.625 retained\n";
    }
    std::cout << backend << " reflected vertex array: locations 2 -> 3, red 0.375 -> 0.625\n";
    verifyVertexFormats(context, backend, beginFrame, endFrame, readPixel);
    verifyImportedJointInputs(context, backend, beginFrame, endFrame, readPixel);
}

template<class BeginFrame, class EndFrame, class ReadPixel>
void verifyBlockDrawBindings(realtimerenderingengine::RenderContext& context, const char* backend, BeginFrame beginFrame,
    EndFrame endFrame, ReadPixel readPixel) {
    using namespace realtimerenderingengine;
    using compute_test::require;
    auto shader = context.createShader("tests/parameter-block-draws");
    const char* vertex = R"glsl(#version 420 core
layout(location = 0) in vec2 position;
void main() { gl_Position = vec4(position, 0, 1); }
)glsl";
    const char* fragment = R"glsl(#version 420 core
layout(std140, binding = 0) uniform View { float gain; };
layout(std140, binding = 1) uniform Material { vec3 tint; };
layout(std140, binding = 2) uniform Draw { float contribution; };
layout(location = 0) out vec4 color;
void main() { color = vec4(gain * tint * contribution, 1); }
)glsl";
    const float vertices[] = {-1.f, -1.f, 3.f, -1.f, -1.f, 3.f};
    GeometryDesc geometryDesc;
    geometryDesc.vertexCount = 3;
    geometryDesc.layout.strideBytes = 2 * sizeof(float);
    geometryDesc.layout.attributes = {{0, 2, 0}};
    const auto geometry = context.createGeometry(geometryDesc, vertices);
    RenderTargetDesc desc;
    desc.debugName = "tests/parameter-block-draws";
    desc.width = desc.height = 8;
    desc.colors.emplace_back();
    RenderTarget first(context, desc);
    RenderTarget second(context, desc);
    RenderTarget nextView(context, desc);
    require(shader && shader->compileAndReplace(vertex, fragment) && geometry &&
        first.isValid() && second.isValid() && nextView.isValid(), "parameter block fixture resources could not be created");

    const auto draw = [&](RenderTarget& target, float contribution) {
        require(context.beginRendering(target.framebuffer()), "parameter block fixture could not begin its pass");
        DepthStencilState depth;
        depth.depthTest = depth.depthWrite = false;
        context.setDepthStencilState(depth);
        GraphicsPipeline pipeline;
        pipeline.shader = shader.get();
        pipeline.rasterizationState.cullMode = CullMode::None;
        context.bindPipeline(pipeline);
        shader->setFloat("gain", .5f);
        shader->setVec3("tint", {.5f, 0.f, 0.f});
        shader->setFloat("contribution", contribution);
        context.draw(*geometry, 0, 3);
        context.endRendering();
    };
    const auto initialSignature = shader->programLayout()->signature;
    context.beginViewParameters();
    beginFrame();
    draw(first, .5f);
    draw(second, 1.5f);
    context.beginViewParameters();
    std::string revised(fragment);
    revised.insert(revised.find("vec3 tint"), "vec4 offsetColor; ");
    revised.replace(revised.find("gain * tint"), std::string_view("gain * tint").size(), "gain * (tint + offsetColor.rgb)");
    require(shader->compileAndReplace(vertex, revised.c_str()) && shader->programLayout()->signature != initialSignature,
        "parameter block fixture did not publish its changed layout");
    draw(nextView, 2.5f);
    endFrame();

    // 三次绘制共用 View 和 Material 参数组合，已提交的 Draw 值随各自的上传区间保留。
    require(std::abs(readPixel(*first.colorTexture(), 4, 4).r - .125f) < .001f &&
        std::abs(readPixel(*second.colorTexture(), 4, 4).r - .375f) < .001f &&
        std::abs(readPixel(*nextView.colorTexture(), 4, 4).r - .625f) < .001f,
        "named block values did not survive separate draws and view boundaries");
    std::cout << backend << " View/Material/Draw uploads: retained distinct red values 0.125 / 0.375 / 0.625\n";
}

} // 命名空间 shader_test 结束
