#pragma once

#include <Engine/Assets/ShaderLibrary.h>
#include <Engine/Renderer/FullscreenQuad.h>
#include <Engine/Renderer/RenderTarget.h>
#include <Engine/RHI/Shader.h>
#include "compute_buffer_fixture.h"
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <thread>

namespace shader_test {
using compute_test::require;

class IncludeSources {
public:
    explicit IncludeSources(const char* backend)
        : root(std::filesystem::temp_directory_path() /
              (std::string("render-engine-includes-") + backend + "-" +
               std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
        require(std::filesystem::create_directory(root), "could not isolate the shader include sources");
    }
    ~IncludeSources() {
        std::error_code ignored;
        std::filesystem::remove_all(root, ignored);
    }
    void write(const char* relative, std::string_view contents) {
        const auto file = root / relative;
        std::filesystem::create_directories(file.parent_path());
        std::ofstream output(file, std::ios::binary);
        output << contents;
        output.close();
        require(static_cast<bool>(output), "could not write a shader include source");
    }

    const std::filesystem::path root;
};

template<class BeginFrame, class EndFrame, class ReadPixel>
void verifyIncludes(realtimerenderingengine::RenderContext& context, const char* backend,
    BeginFrame beginFrame, EndFrame endFrame, ReadPixel readPixel) {
    using namespace realtimerenderingengine;
    IncludeSources files(backend);
    files.write("screen.vert", "#version 420 core\nlayout(location = 0) in vec2 p;\n"
        "void main() { gl_Position = vec4(p, 0, 1); }\n");
    files.write("main.frag", R"glsl(#version 420 core
/* #include "unused.glsl" */
/\
*
#include "unused-spliced.glsl"
*/
#include "common/left.glsl" // 相对路径从当前源文件开始解析。
# include /* 路径前允许注释 */ "common/right.glsl"
#ifdef ENABLE_BROKEN_INCLUDE
#include "inactive.glsl"
#endif
#define ALPHA /* 块注释内部的换行属于宏定义。
              */ 1.0
#ifdef ENABLE_UNMATCHED_ENDIF
#include "unmatched.glsl"
#endif
#ifdef ENABLE_UNCLOSED_IF
#include "unclosed.glsl"
#endif
#ifndef SHIFT
#define SHIFT 0.0
#endif
layout(location = 0) out vec4 color;
void main() { color = vec4(getRed() + SHIFT, 0, 0, ALPHA); }
)glsl");
    files.write("common/left.glsl", "#include \"nested/tone.glsl\"\r\n");
    files.write("common/right.glsl", "#include \\\r\n  \"./nested/../nested/tone.glsl\"\r\n");
    files.write("inactive.glsl", "/* 只有启用该 include 时才应拒绝未闭合的块注释。");
    // 若子文件能结束父文件的条件，它会在关闭的分支里把 ALPHA 改成 0。
    files.write("unmatched.glsl", "#endif\n#undef ALPHA\n#define ALPHA 0.0\n#if 1\n");
    files.write("unclosed.glsl", "#if 1\n#define UNEXPECTED_VALUE 1\n");
    files.write("standalone.frag", "#version 420 core\nlayout(location = 0) out vec4 color;\n"
        "void main() { color = vec4(.75, 0, 0, 1); }\n");
    const auto writeTone = [&](const char* red) {
        files.write("common/nested/tone.glsl", std::string("#ifndef TEST_TONE\n#define TEST_TONE\nfloat getRed() { return ") +
            red + "; }\n#endif\n// 文件结束于没有行尾的反斜杠 \\");
    };
    writeTone("0.25");

    ShaderLibrary shaders(context);
    shaders.setRootPath(files.root.generic_string());
    shaders.registerPass("tests/include", ShaderPassType::Forward, {"screen.vert", "main.frag", ""});
    shaders.registerPass("tests/unrelated", ShaderPassType::Forward, {"screen.vert", "standalone.frag", ""});
    const ShaderHandle primary("tests/include"), shifted("tests/include", {"SHIFT 0.125"}), unrelated("tests/unrelated");
    const auto base = shaders.get(primary);
    const auto expansions = shaders.getStats().sourceExpansions;
    const auto variant = shaders.get(shifted);
    require(expansions == 2 && shaders.getStats().sourceExpansions == expansions,
        "macro variants did not share expanded vertex and fragment sources");
    const auto other = shaders.get(unrelated);
    require(base && variant && other, "file include fixture did not compile all three programs");

    RenderTargetDesc desc;
    desc.width = desc.height = 8;
    desc.debugName = "tests/include color";
    desc.colors.emplace_back();
    RenderTarget target(context, desc);
    const auto quad = createFullscreenQuad(context);
    require(target.isValid() && quad, "shader include readback resources could not be created");
    const auto expectRed = [&](Shader& shader, float red) {
        beginFrame();
        require(context.beginRendering(target.framebuffer()), "shader include rendering could not begin");
        DepthStencilState depth;
        depth.depthTest = depth.depthWrite = false;
        context.setDepthStencilState(depth);
        GraphicsPipeline pipeline;
        pipeline.shader = &shader;
        pipeline.rasterizationState.cullMode = CullMode::None;
        context.bindPipeline(pipeline);
        context.draw(*quad, 0, 6);
        context.endRendering();
        endFrame();
        const auto pixel = readPixel(*target.colorTexture(), 4, 4);
        require(std::abs(pixel.r - red) < .001f && std::abs(pixel.a - 1.f) < .001f,
            "shader include output did not match the active program");
    };
    const auto poll = [&] {
        // 走渲染器使用的正常轮询入口，等到 500 ms 的文件采样间隔过去。
        std::this_thread::sleep_for(std::chrono::milliseconds(510));
        shaders.updateHotReload();
    };
    const auto stats = [&] { return shaders.getStats(); };

    expectRed(*base, .25f);
    expectRed(*variant, .375f);
    files.write("unused.glsl", "#error The commented include was expanded\n");
    files.write("unused-spliced.glsl", "#error The continued block comment was expanded\n");
    shaders.updateHotReload();
    require(stats().successfulReloads == 0 && stats().failedReloads == 0, "comments created shader dependencies");
    writeTone("0.50");
    poll();
    require(stats().successfulReloads == 2 && stats().failedReloads == 0 &&
        shaders.get(primary) == base && shaders.get(shifted) == variant && shaders.get(unrelated) == other,
        "changing the nested file did not recompile only its two variants");
    expectRed(*base, .5f);
    expectRed(*variant, .625f);
    expectRed(*other, .75f);

    files.write("common/nested/tone.glsl", "#include \"../left.glsl\"\n");
    poll();
    require(stats().successfulReloads == 2 && stats().failedReloads == 2, "the include cycle did not reject both candidates");
    expectRed(*base, .5f);
    require(std::filesystem::remove(files.root / "common/nested/tone.glsl"), "could not remove the nested file");
    poll();
    require(stats().failedReloads == 4, "the missing nested file did not invalidate its dependents");
    expectRed(*variant, .625f);
    poll();
    require(stats().failedReloads == 4, "unchanged missing file was compiled again");

    writeTone("0.875");
    poll();
    require(stats().successfulReloads == 4 && stats().failedReloads == 4, "restoring the nested file did not recover both variants");
    expectRed(*base, .875f);
    expectRed(*variant, 1.f);
    std::cout << backend << " includes: two dependents, retained on cycle and missing file, restored 0.875/1.0\n";

    files.write("paired.frag", "#version 420 core\n#include \"paired.glsl\"\nlayout(location = 0) out vec4 color;\n"
        "void main() { color = vec4(PAIRED_RED, 0, 0, 1); }\n");
    files.write("paired.glsl", "#define PAIRED_RED 0.125\n");
    ShaderPassDesc pairedPass{"screen.vert", "paired.frag", ""};
    pairedPass.supportsRigidVelocity = true;
    shaders.registerPass("tests/paired", ShaderPassType::Forward, pairedPass);
    const ShaderHandle pairHandle("tests/paired");
    const auto forward = shaders.get(pairHandle);
    const auto motion = shaders.getRigidVelocityVariant(pairHandle);
    require(forward && motion, "the matching surface variant was not initially available");
    files.write("paired.glsl", "#ifdef ENGINE_RIGID_VELOCITY\n#error Intentional surface variant failure\n#endif\n"
        "#define PAIRED_RED 0.25\n");
    poll();
    require(!shaders.getRigidVelocityVariant(pairHandle) && motion->isValid(),
        "surface lookup paired the new forward shader with the retained old variant");
    expectRed(*forward, .25f);
    expectRed(*motion, .125f);
    files.write("paired.glsl", "#define PAIRED_RED 0.375\n");
    poll();
    require(shaders.getRigidVelocityVariant(pairHandle) == motion, "surface lookup did not recover after matching reloads");
    expectRed(*forward, .375f);
    expectRed(*motion, .375f);

    // 旧键把宏之间的分隔符与表达式中的加号混为一谈。直接读回 #ifdef 的两个分支。
    files.write("keys.frag", "#version 420 core\nlayout(location = 0) out vec4 color;\n"
        "void main() {\n#ifdef B\n color = vec4(0.75, 0, 0, 1);\n#else\n color = vec4(0.25, 0, 0, 1);\n#endif\n}\n");
    shaders.registerPass("tests/keys", ShaderPassType::Forward, {"screen.vert", "keys.frag", ""});
    const auto expression = shaders.get(ShaderHandle("tests/keys", {"A 1+B"}));
    const auto twoMacros = shaders.get(ShaderHandle("tests/keys", {"A 1", "B"}));
    require(expression && twoMacros && expression != twoMacros &&
        shaders.get(ShaderHandle("tests/keys", {"B", "A 1", "B"})) == twoMacros,
        "macro expression aliased distinct defines or equivalent defines missed the cache");
    expectRed(*expression, .25f);
    expectRed(*twoMacros, .75f);
    require(!shaders.getPassStrict(ShaderHandle(primary.name, {"ENABLE_BROKEN_INCLUDE"}), ShaderPassType::Forward),
        "activating the include with an unterminated comment did not reject the program");
    require(!shaders.getPassStrict(ShaderHandle(primary.name, {"ENABLE_UNMATCHED_ENDIF"}), ShaderPassType::Forward),
        "activating an unmatched endif did not reject the program");
    require(!shaders.getPassStrict(ShaderHandle(primary.name, {"ENABLE_UNCLOSED_IF"}), ShaderPassType::Forward),
        "activating an unclosed conditional did not reject the program");
    std::cout << backend << " includes: inactive malformed file isolated, divergent surface variants rejected and restored\n";
}

} // 命名空间 shader_test 结束
