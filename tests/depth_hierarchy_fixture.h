#pragma once

#include "compute_buffer_fixture.h"
#include "mesh_upload_fixture.h"
#include "shader_include_fixture.h"
#include <Engine/Assets/AssetManager.h>
#include <Engine/Assets/AssetTypes.h>
#include <Engine/Base/Camera.h>
#include <Engine/Renderer/FullscreenQuad.h>
#include <Engine/Renderer/Renderer.h>
#include <Engine/RHI/Shader.h>
#include <Engine/Scene/Scene.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <string_view>

namespace surface_test {

template<class BeginFrame, class EndFrame, class ReadPixels>
void verifyDepthHierarchy(realtimerenderingengine::RenderContext& context, const char* backend, bool supported,
    BeginFrame beginFrame, EndFrame endFrame, ReadPixels readPixels, const std::function<void()>& failReduction = {}) {
    using namespace realtimerenderingengine;
    using compute_test::require;
    AssetManager assets(context, ".");
    shader_test::IncludeSources sources(backend);
    auto& shaders = assets.getShaderLibrary();
    const ShaderHandle reduction(ShaderLibrary::SceneDepthReduceShaderName());
    constexpr auto sourceName = "reduce.comp";
    std::string originalSource;
    if (supported) {
        std::ifstream file("resources/shaders/scene_depth_reduce.comp", std::ios::binary);
        require(static_cast<bool>(file), "Hi-Z reference shader source is unavailable");
        originalSource.assign(std::istreambuf_iterator<char>(file), {});
        sources.write(sourceName, originalSource);
        require(shaders.registerComputePass(reduction.name, {(sources.root / sourceName).generic_string(), {},
            {{0, TextureFormat::RGBA32_Float, TextureAccess::StorageRead}, {1, TextureFormat::RGBA32_Float, TextureAccess::StorageWrite}}}),
            "Hi-Z test could not register the isolated shader");
    }
    Renderer renderer(context, assets);
    const Camera camera(glm::vec3(0.f));
    auto program = context.createShader("tests/read-depth-hierarchy");
    require(program && program->compileAndReplace(R"glsl(#version 420 core
layout(location = 0) in vec2 position;
void main() { gl_Position = vec4(position, 0.0, 1.0); }
)glsl", R"glsl(#version 420 core
uniform sampler2D hierarchy;
uniform int levels;
layout(location = 0) out vec4 bounds;
void main() {
    // 将各级实际纹素自下而上排入同一个浮点读回附件，包括每个奇数边界。
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    for (int level = 0; level < levels; ++level) {
        ivec2 extent = textureSize(hierarchy, level);
        if (pixel.y < extent.y) {
            bounds = pixel.x < extent.x ? texelFetch(hierarchy, pixel, level) : vec4(0.0);
            return;
        }
        pixel.y -= extent.y;
    }
    bounds = vec4(0.0);
}
)glsl"), "Hi-Z readback shader could not compile");
    const auto quad = createFullscreenQuad(context);
    require(quad != nullptr, "Hi-Z readback quad could not upload");

    const auto checkScene = [&](glm::ivec2 extent) {
        Scene scene("Hi-Z depth intervals");
        renderer.resize(extent.x, extent.y);
        const auto view = camera.getView(float(extent.x) / extent.y);
        const auto viewFromClip = glm::inverse(view.projection);
        const auto worldFromView = glm::inverse(view.view);
        std::vector<float> depth(extent.x * extent.y, 0.f);
        const auto addPanel = [&](const char* name, glm::ivec4 rectangle, float viewDepth, bool transparent = false) {
            MeshAsset mesh;
            mesh.hasNormals = true;
            for (const glm::ivec2 pixel : {glm::ivec2(rectangle.x, rectangle.y), glm::ivec2(rectangle.z, rectangle.y),
                    glm::ivec2(rectangle.z, rectangle.w), glm::ivec2(rectangle.x, rectangle.w)}) {
                const auto ndc = glm::vec2(pixel) / glm::vec2(extent) * 2.f - 1.f;
                const auto ray = viewFromClip * glm::vec4(ndc, -1.f, 1.f);
                MeshVertex vertex{};
                vertex.position = glm::vec3(worldFromView * glm::vec4(glm::vec3(ray) * (viewDepth / -ray.z), 1.f));
                vertex.normal = {0, 0, 1};
                mesh.vertices.push_back(vertex);
                mesh.localBounds.encapsulate(vertex.position);
            }
            mesh.indices = {0, 1, 2, 0, 2, 3};
            auto material = std::make_shared<MaterialAsset>();
            material->material.emissiveColor = glm::vec3(.2f);
            if (transparent) {
                material->material.alphaMode = MaterialAlphaMode::Blend;
                material->material.opacity = .5f;
            }
            auto meshInstance = std::make_unique<Mesh>();
            meshInstance->resource = mesh_test::upload(assets, name, mesh);
            meshInstance->localBounds = mesh.localBounds;
            meshInstance->hasNormals = true;
            meshInstance->materialAsset = material;
            meshInstance->castShadows = false;
            auto node = std::make_unique<SceneNode>(name);
            require(meshInstance->resource != nullptr, "Hi-Z panel could not be uploaded");
            node->addMesh(std::move(meshInstance));
            require(scene.attach(std::move(node)), "Hi-Z panel could not attach");
            if (transparent) return;
            for (int y = rectangle.y; y < rectangle.w; ++y) {
                for (int x = rectangle.x; x < rectangle.z; ++x) {
                    float& previous = depth[y * extent.x + x];
                    previous = previous > 0.f ? (std::min)(previous, viewDepth) : viewDepth;
                }
            }
        };
        if (extent.x > 1) {
            addPanel("hi-z:interior", {1, 2, extent.x - 2, extent.y - 2}, 3.f);
            addPanel("hi-z:overlap", {6, 5, 9, 7}, 2.f);
            addPanel("hi-z:last-column", {extent.x - 1, 2, extent.x, extent.y - 1}, 1.1f);
            addPanel("hi-z:last-row", {2, extent.y - 1, extent.x, extent.y}, 7.5f);
        } else {
            addPanel("hi-z:single-column-interior", {0, 1, 1, extent.y - 2}, 3.f);
            addPanel("hi-z:single-column-tail", {0, extent.y - 1, 1, extent.y}, 7.5f);
        }
        addPanel(extent.x > 1 ? "hi-z:transparent" : "hi-z:single-column-transparent", {0, 0, extent.x, 4}, .55f, true);

        RenderFrameOptions options;
        options.exportSceneDepth = true;
        options.exportDepthHierarchy = true;
        if (!supported) {
            beginFrame();
            const auto frame = renderer.renderFrame(scene, camera, options);
            endFrame();
            require(frame.color && frame.sceneDepth && !frame.sceneDepthHierarchy &&
                renderer.getLastRenderGraphStats().failedPassCount == 0, "a backend without hierarchy support did not retain base depth");
            return;
        }
        const auto verifyPublished = [&](const char* label) {
            beginFrame();
            const auto frame = renderer.renderFrame(scene, camera, options);
            require(frame.color && frame.sceneDepth, "Hi-Z request lost the normal single-sample scene");
            const auto* hierarchy = frame.sceneDepthHierarchy;
            require(hierarchy && hierarchy->width() == extent.x && hierarchy->height() == extent.y &&
                renderer.getLastRenderGraphStats().failedPassCount == 0, "Hi-Z frame hierarchy was not published at scene extent");
            const auto levels = textureMipCount(hierarchy->desc());
            int atlasHeight = 0;
            for (std::uint32_t level = 0; level < levels; ++level) atlasHeight += mipExtent(extent.y, level);
            RenderTargetDesc desc;
            desc.debugName = "tests/hi-z-atlas";
            desc.width = extent.x;
            desc.height = atlasHeight;
            desc.colors.emplace_back();
            RenderTarget atlas(context, desc);
            require(atlas.isValid() && context.transitionTexture(*hierarchy, TextureAccess::ShaderSample, {}) &&
                context.beginRendering(atlas.framebuffer()), "Hi-Z sampling target unavailable");
            context.setDepthStencilState({false, false});
            GraphicsPipeline pipeline;
            pipeline.shader = program.get();
            pipeline.rasterizationState.cullMode = CullMode::None;
            context.bindPipeline(pipeline);
            require(context.bindPassTexture2D(0, *hierarchy), "Hi-Z readback could not bind texture");
            program->setInt("hierarchy", 0);
            program->setInt("levels", levels);
            context.draw(*quad, 0, 6);
            context.endRendering();
            endFrame();

            const auto actual = readPixels(*atlas.colorTexture());
            int firstRow = 0;
            float maxError = 0.f;
            glm::vec2 last(0.f);
            for (std::uint32_t level = 0; level < levels; ++level) {
                const auto width = mipExtent(extent.x, level), height = mipExtent(extent.y, level);
                std::vector<glm::vec2> expected(width * height, glm::vec2(0.f));
                // 从全分辨率直接分配每个有效表面，独立核对逐级归约及边缘格的覆盖范围。
                for (int y = 0; y < extent.y; ++y) {
                    for (int x = 0; x < extent.x; ++x) {
                        const float z = depth[y * extent.x + x];
                        if (z == 0.f) continue;
                        const auto targetX = (std::min)(static_cast<std::uint32_t>(x) >> level, width - 1);
                        const auto targetY = (std::min)(static_cast<std::uint32_t>(y) >> level, height - 1);
                        auto& bounds = expected[targetY * width + targetX];
                        bounds.x = bounds.x > 0.f ? (std::min)(bounds.x, z) : z;
                        bounds.y = (std::max)(bounds.y, z);
                    }
                }
                for (std::uint32_t y = 0; y < height; ++y) {
                    for (std::uint32_t x = 0; x < width; ++x) {
                        const auto value = actual[(firstRow + y) * extent.x + x];
                        const auto error = glm::length(glm::vec2(value) - expected[y * width + x]);
                        if (!std::isfinite(error) || error >= .0003f) {
                            const auto bounds = expected[y * width + x];
                            std::cerr << backend << " Hi-Z " << label << " mip " << level << " pixel " << x << '/' << y
                                      << " expected=" << bounds.x << '/' << bounds.y << " actual=" << value.r << '/' << value.g << '\n';
                            require(false, "Hi-Z interval differed from scene depth reference");
                        }
                        maxError = (std::max)(maxError, error);
                        last = glm::vec2(value);
                    }
                }
                firstRow += height;
            }
            std::cout << backend << " Hi-Z " << label << ' ' << extent.x << 'x' << extent.y << " levels=" << levels << ", top="
                      << last.x << '/' << last.y << ", max interval error=" << maxError << '\n';
        };
        verifyPublished("initial");

        if (extent.x > 1) {
            const auto initial = shaders.getComputePass(reduction);
            require(initial && initial->layout().localSize == std::array{8u, 8u, 1u}, "unexpected initial Hi-Z local size");
            constexpr std::string_view declaration = "local_size_x = 8, local_size_y = 8";
            const auto declarationAt = originalSource.find(declaration);
            require(declarationAt != std::string::npos, "could not locate Hi-Z dispatch size");
            std::string resizedSource = originalSource;
            resizedSource.replace(declarationAt, declaration.size(), "local_size_x = 4, local_size_y = 3");
            sources.write(sourceName, resizedSource);
            shaders.requestReload();
            // 改动最后一列，才能区分同尺寸复用时本轮覆盖的结果及旧 mip 的残留数据。
            addPanel("hi-z:hot-reload-tail", {extent.x - 1, 0, extent.x, 1}, .75f);
            verifyPublished("reloaded 4x3x1");
            const auto resizedPipeline = shaders.getComputePass(reduction);
            require(resizedPipeline && resizedPipeline != initial && resizedPipeline->layout().localSize == std::array{4u, 3u, 1u},
                "Hi-Z hot reload did not publish the modified local size");

            std::string invalidSource = originalSource;
            invalidSource.replace(declarationAt, declaration.size(), "local_size_x = 4, local_size_y = 3, local_size_z = 2");
            sources.write(sourceName, invalidSource);
            shaders.requestReload();
            beginFrame();
            const auto fallback = renderer.renderFrame(scene, camera, options);
            endFrame();
            const auto invalidPipeline = shaders.getComputePass(reduction);
            require(invalidPipeline && invalidPipeline->layout().localSize[2] == 2 && fallback.color && fallback.sceneDepth &&
                !fallback.sceneDepthHierarchy && renderer.getLastRenderGraphStats().failedPassCount == 0,
                "a multi-plane workgroup did not bypass Hi-Z and preserve base depth");
            sources.write(sourceName, originalSource);
            shaders.requestReload();
            std::cout << backend << " Hi-Z rejected local Z=2 with base scene depth retained\n";
        }

        if (failReduction && extent.x > 1) {
            // 先得到一份有效层级，再让同尺寸的复用纹理更新失败，旧 mip 不能冒充当前帧已写入的内容。
            beginFrame();
            failReduction();
            const auto fallback = renderer.renderFrame(scene, camera, options);
            endFrame();
            require(fallback.color && fallback.sceneDepth && !fallback.sceneDepthHierarchy &&
                renderer.getLastRenderGraphStats().failedPassCount == 1, "failed Hi-Z level leaked stale hierarchy or lost the scene");
            beginFrame();
            const auto recovered = renderer.renderFrame(scene, camera, options);
            endFrame();
            require(recovered.sceneDepthHierarchy && renderer.getLastRenderGraphStats().failedPassCount == 0,
                "Hi-Z hierarchy did not recover after a failed mip reduction");
            std::cout << backend << " Hi-Z failed level retained scene depth and recovered on retry\n";
        }

        RenderFrameOptions msaa = options;
        msaa.sceneSamples = 4;
        beginFrame();
        const auto multisampled = renderer.renderFrame(scene, camera, msaa);
        endFrame();
        if (multisampled.sceneSamples > 1) {
            require(multisampled.color && !multisampled.sceneDepthHierarchy,
                "MSAA unexpectedly published Hi-Z without sampleable depth");
            std::cout << backend << " Hi-Z bypass at actual samples=" << multisampled.sceneSamples << '\n';
        }
    };
    checkScene({17, 13});
    if (supported) checkScene({1, 11});
    else std::cout << backend << " Hi-Z capability fallback preserved base scene depth\n";
}

} // 命名空间 surface_test 结束
