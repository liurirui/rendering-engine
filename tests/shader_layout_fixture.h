#pragma once

#include <Engine/Renderer/RenderTarget.h>
#include <Engine/RHI/RenderContext.h>
#include <Engine/RHI/Shader.h>
#include <Engine/RHI/ShaderLayout.h>
#include "compute_buffer_fixture.h"
#include <algorithm>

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
    if (context.backend() == RenderBackend::Vulkan) {
        const auto valid = shader->programLayout()->signature;
        const char* integerVertex = R"glsl(#version 420 core
layout(location = 0) in ivec2 position;
layout(location = 0) out float red;
void main() { gl_Position = vec4(position, 0, 1); red = float(position.x); }
)glsl";
        require(!shader->compileAndReplace(integerVertex, fragment) && shader->programLayout()->signature == valid,
            "Vulkan published an input format the renderer cannot bind");
    }
    std::cout << backend << " reflected vertex array: locations 2 -> 3, red 0.375 -> 0.625\n";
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
