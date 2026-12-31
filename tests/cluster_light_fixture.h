#pragma once

#include "compute_buffer_fixture.h"
#include "shader_include_fixture.h"
#include <Engine/Base/Camera.h>
#include <Engine/Renderer/Lighting/ClusteredLights.h>
#include <Engine/Renderer/Lighting/LocalLights.h>
#include <Engine/Renderer/RenderFrameInput.h>
#include <cmath>
#include <functional>
#include <iterator>
#include <limits>

namespace compute_test {

template<class BeginFrame, class SubmitFrame>
void verifyClusterLightLists(RenderContext& context, const char* backend, BeginFrame beginFrame, SubmitFrame submitFrame,
    const std::function<void()>& rejectNextFill = {}) {
    const glm::ivec2 extent(65, 65);
    constexpr float nearDepth = .1f, farDepth = 16.f;
    const Camera camera;
    const auto view = camera.getView(1.f);
    const auto worldFromView = glm::inverse(view.view);
    const auto viewFromClip = glm::inverse(view.projection);
    const auto rayAt = [&](glm::vec2 edge) {
        const glm::vec2 ndc = edge / glm::vec2(extent) * 2.f - 1.f;
        const glm::vec4 unprojected = viewFromClip * glm::vec4(ndc, -1.f, 1.f);
        return glm::vec3(unprojected) / -unprojected.z;
    };
    const auto worldPoint = [&](glm::vec3 position) { return glm::vec3(worldFromView * glm::vec4(position, 1.f)); };
    const auto worldDirection = [&](glm::vec3 direction) { return glm::mat3(worldFromView) * direction; };

    const auto boundaryPosition = rayAt({32.f, 16.f}) * 2.f;
    const glm::vec3 crossingPosition(0, 0, .017f);
    PointLight boundary(worldPoint(boundaryPosition), glm::vec3(1), 1.f);
    boundary.setRange(.137f);
    PointLight crossing(worldPoint(crossingPosition), glm::vec3(1), 1.f);
    crossing.setRange(.173f);
    PointLight infinite(worldPoint(glm::vec3(0)), glm::vec3(1), 1.f);
    infinite.setRange(std::numeric_limits<float>::infinity());
    PointLight disabled(worldPoint(glm::vec3(0)), glm::vec3(1), 0.f);
    SpotLight facing(worldPoint({0, 0, -.85f}), worldDirection({0, 0, -1}), glm::vec3(1), 1.f);
    SpotLight away(facing.getPosition(), worldDirection({0, 0, 1}), glm::vec3(1), 1.f);
    facing.setRange(.95f);
    away.setRange(.95f);
    facing.setCone(12.f, 18.f);
    away.setCone(12.f, 18.f);
    RenderFrameInput input;
    input.pointLights = {&boundary, &crossing, &infinite, &disabled};
    input.spotLights = {&facing, &away};
    const auto lights = collectLocalLights(input);
    constexpr auto clusterSource = "resources/shaders/lighting/cluster_lists.comp";
    constexpr auto commonSource = "resources/shaders/lighting/cluster_common.glsl";
    constexpr auto dataSource = "resources/shaders/lighting/cluster_data.glsl";
    constexpr auto addressSource = "resources/shaders/lighting/cluster_address.glsl";
    const auto readSource = [](const char* path) {
        std::ifstream file(path, std::ios::binary);
        require(static_cast<bool>(file), "cluster shader source could not be opened");
        return std::string(std::istreambuf_iterator<char>(file), {});
    };
    shader_test::IncludeSources files(backend);
    const auto originalShader = readSource(clusterSource);
    const auto originalCommon = readSource(commonSource);
    files.write(clusterSource, originalShader);
    files.write(commonSource, originalCommon);
    files.write(dataSource, readSource(dataSource));
    files.write(addressSource, readSource(addressSource));
    ShaderLibrary library(context);
    library.setRootPath(files.root.generic_string());
    const auto schedule = [&](RenderGraph& graph, std::uint32_t capacity, ClusterReadback readback = ClusterReadback::Metrics) {
        const auto programs = library.getClusterLightBuildPrograms();
        return programs ? addClusterLightPasses(context, *programs, graph, lights, view, extent, nearDepth, farDepth,
            capacity, readback) : nullptr;
    };

    struct Readback {
        glm::uvec3 dimensions{0};
        std::vector<ClusterLightSpan> spans;
        std::vector<std::uint32_t> indices;
        ClusterLightMetrics metrics;
    };
    const auto capture = [&](std::uint32_t capacity) {
        RenderGraph graph;
        beginFrame();
        const auto grid = schedule(graph, capacity, ClusterReadback::Lists);
        const bool ran = grid && graph.executeForOutputs(&context) && graph.stats().failedPassCount == 0 &&
            graph.stats().skippedPassCount == 0 && grid->metricsReady;
        submitFrame();
        require(ran, "cluster light compute or its readback barrier failed");
        Readback result;
        result.dimensions = grid->dimensions;
        result.spans.resize(grid->spans.range().byteSize / sizeof(ClusterLightSpan));
        require(context.readBuffer(*grid->metrics.native, grid->metrics.range(), &result.metrics) &&
            context.readBuffer(*grid->spans.native, grid->spans.range(), result.spans.data()), "cluster spans and metrics could not be read");
        require(result.metrics.writtenIndices <= capacity, "GPU reported writing more cluster indices than its capacity");
        result.indices.resize(result.metrics.writtenIndices);
        if (!result.indices.empty()) {
            require(context.readBuffer(*grid->indices.native, {0, result.indices.size() * sizeof(std::uint32_t)}, result.indices.data()),
                "cluster indices could not be read");
        }
        return result;
    };

    const auto full = capture(2048);
    require(full.dimensions == glm::uvec3(3, 3, ClusterLightGrid::depthSlices) && full.metrics.overflowIndices == 0 &&
        full.metrics.writtenIndices == full.metrics.requestedIndices, "cluster dimensions or full-budget counts differ");
    const auto includes = [&](const ClusterLightSpan& span, std::uint32_t light) {
        const auto begin = full.indices.begin() + span.offset;
        return std::find(begin, begin + span.count, light) != begin + span.count;
    };
    const auto depthEdge = [&](std::uint32_t slice) {
        return nearDepth * std::pow(farDepth / nearDepth, float(slice) / float(full.dimensions.z));
    };
    std::uint32_t accumulated = 0, peak = 0, crossingSlices = 0;
    for (std::size_t index = 0; index < full.spans.size(); ++index) {
        const auto span = full.spans[index];
        require(span.offset == accumulated && span.count <= full.indices.size() - accumulated, "cluster spans are not continuous");
        accumulated += span.count;
        peak = (std::max)(peak, span.count);
        require(includes(span, 2) && !includes(span, 3), "unbounded or disabled point light was misclassified");
        const auto column = static_cast<std::uint32_t>(index % full.dimensions.x);
        const auto row = static_cast<std::uint32_t>(index / full.dimensions.x % full.dimensions.y);
        const auto slice = static_cast<std::uint32_t>(index / (full.dimensions.x * full.dimensions.y));
        const glm::uvec2 lower = glm::uvec2(column, row) * ClusterLightGrid::tileSize;
        const glm::uvec2 upper = glm::min(lower + ClusterLightGrid::tileSize, glm::uvec2(extent));
        const float start = depthEdge(slice), finish = depthEdge(slice + 1);
        const auto lowRay = rayAt(glm::vec2(lower));
        const auto highRay = rayAt(glm::vec2(upper));
        const glm::vec3 low(glm::vec2(glm::min(lowRay * start, lowRay * finish)), -finish);
        const glm::vec3 high(glm::vec2(glm::max(highRay * start, highRay * finish)), -start);
        const auto intersects = [&](glm::vec3 position, float range) {
            const auto delta = position - glm::clamp(position, low, high);
            return glm::dot(delta, delta) <= range * range;
        };
        require(includes(span, 0) == intersects(boundaryPosition, boundary.getRange()) &&
            includes(span, 1) == intersects(crossingPosition, crossing.getRange()), "GPU point light list differs from CPU sphere-box reference");
        if (includes(span, 1)) ++crossingSlices;
    }
    require(accumulated == full.metrics.writtenIndices && peak == full.metrics.maxLightsInCluster && crossingSlices > 1,
        "cluster peak, sum, or near-plane coverage differs from the spans");
    const auto centralCell = [&](std::uint32_t x, std::uint32_t y, float depth) {
        const auto slice = static_cast<std::uint32_t>(std::log(depth / nearDepth) / std::log(farDepth / nearDepth) * full.dimensions.z);
        return full.spans[(slice * full.dimensions.y + y) * full.dimensions.x + x];
    };
    require(includes(centralCell(0, 0, 2.f), 0) && includes(centralCell(1, 0, 2.f), 0),
        "a light straddling a screen boundary was lost on one side");
    const auto spotCell = centralCell(1, 1, 1.45f);
    require(includes(spotCell, 4) && !includes(spotCell, 5), "cluster cone accept and reject paths differ");

    const auto limited = capture(7);
    require(limited.metrics.requestedIndices == full.metrics.requestedIndices && limited.metrics.writtenIndices == 7 &&
        limited.metrics.overflowIndices == full.metrics.requestedIndices - 7 &&
        std::equal(limited.indices.begin(), limited.indices.end(), full.indices.begin()), "overflow did not preserve the available prefix");
    for (std::size_t index = 0; index < full.spans.size(); ++index) {
        const auto offset = (std::min)(full.spans[index].offset, 7u);
        require(limited.spans[index].offset == offset && limited.spans[index].count == (std::min)(full.spans[index].count, 7u - offset),
            "an overflowed cluster span exceeded capacity");
    }
    const auto emptyBudget = capture(0);
    require(emptyBudget.indices.empty() && emptyBudget.metrics.requestedIndices == full.metrics.requestedIndices &&
        emptyBudget.metrics.overflowIndices == full.metrics.requestedIndices &&
        std::all_of(emptyBudget.spans.begin(), emptyBudget.spans.end(), [](const auto& span) { return !span.offset && !span.count; }),
        "zero index budget published a nonempty list");

    {
        RenderGraph graph;
        beginFrame();
        const auto grid = schedule(graph, 7, ClusterReadback::None);
        const bool executed = grid && graph.executeForOutputs(&context);
        submitFrame();
        require(executed && graph.stats().culledPassCount == 3 && !grid->metricsReady,
            "unused volume light grid kept compute passes");
    }

    const auto verifyMetricsOnly = [&](bool failFill) {
        RenderGraph graph;
        beginFrame();
        const auto grid = schedule(graph, 7);
        if (failFill) rejectNextFill();
        const bool executed = grid && graph.executeForOutputs(&context);
        submitFrame();
        require(executed && graph.stats().culledPassCount == 0, "metrics-only graph must retain the fill pass");
        if (failFill) {
            require(graph.stats().failedPassCount == 1 && graph.stats().skippedPassCount == 1 && !grid->metricsReady,
                "metrics were published after fill failed");
            return;
        }
        ClusterLightMetrics metrics;
        require(graph.stats().failedPassCount == 0 && grid->metricsReady &&
            context.readBuffer(*grid->metrics.native, grid->metrics.range(), &metrics) &&
            metrics.writtenIndices == 7 && metrics.overflowIndices == limited.metrics.overflowIndices,
            "metrics-only graph failed to publish completed index statistics");
    };
    verifyMetricsOnly(false);
    if (rejectNextFill) verifyMetricsOnly(true);

    // 修改共享筛选后，只让 Fill 的缓冲区布局与已注册的管线约定冲突。
    constexpr std::string_view filter = "bool intersectsCluster(ClusterBounds bounds, LocalLightData light) {";
    constexpr std::string_view fillBinding = "binding = 3) writeonly buffer Indices";
    auto modifiedCommon = originalCommon;
    auto modifiedShader = originalShader;
    const auto filterOffset = modifiedCommon.find(filter);
    const auto bindingOffset = modifiedShader.find(fillBinding);
    require(filterOffset != std::string::npos && bindingOffset != std::string::npos, "cluster reload fixture no longer matches source");
    modifiedCommon.insert(filterOffset + filter.size(), "\n    if (light.kind == 0) return false;");
    modifiedShader.replace(bindingOffset, fillBinding.size(), "binding = 4) writeonly buffer Indices");
    const ShaderHandle countHandle(ShaderLibrary::ClusterLightCountShaderName(), {"ENGINE_CLUSTER_COUNT"});
    const ShaderHandle fillHandle(ShaderLibrary::ClusterLightFillShaderName(), {"ENGINE_CLUSTER_FILL"});
    const auto oldCount = library.getComputePass(countHandle);
    const auto oldFill = library.getComputePass(fillHandle);
    files.write(commonSource, modifiedCommon);
    files.write(clusterSource, modifiedShader);
    library.updateHotReload(true);
    const auto newCount = library.getComputePass(countHandle);
    require(newCount && newCount != oldCount && library.getComputePass(fillHandle) == oldFill,
        "fixture did not publish a new count pipeline and retain the old fill pipeline");
    RenderGraph mismatched;
    beginFrame();
    const auto rejected = schedule(mismatched, 2048);
    submitFrame();
    require(!rejected, "mixed source versions must not publish a cluster list");
    files.write(commonSource, originalCommon);
    files.write(clusterSource, originalShader);
    library.updateHotReload(true);
    const auto restored = capture(2048);
    require(restored.indices == full.indices && restored.metrics.writtenIndices == full.metrics.writtenIndices,
        "matching source versions did not restore the original list");

    std::cout << backend << " cluster lists: cells=" << full.spans.size() << ", requested=" << full.metrics.requestedIndices
              << ", max=" << peak << ", near-plane cells=" << crossingSlices << ", capacity=7, overflow=" << limited.metrics.overflowIndices << '\n';
    std::cout << backend << " cluster publication: metrics-only graph retained fill, divergent versions rejected and restored";
    if (rejectNextFill) std::cout << ", failed fill withheld metrics";
    std::cout << '\n';
}

} // 命名空间 compute_test 结束
