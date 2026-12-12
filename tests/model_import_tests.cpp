#include <Assets/ModelImporter.h>
#include <filesystem>
#include <chrono>
#include <thread>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>

using namespace realtimerenderingengine;
namespace fs = std::filesystem;

namespace {
void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void verifyManifest() {
    AssetManifest manifest;
    const auto id = manifest.registerSource("models/./box.obj");
    require(!id.empty() && id == manifest.registerSource("models\\box.obj") &&
        manifest.registerSource("../outside.obj").empty(), "manifest alias or root mismatch");
    require(manifest.relocate(id, "models/new box.obj"), "move lost asset ID");
    const auto copy = manifest.registerSource("models/box.obj");
    require(!copy.empty() && copy != id && !manifest.relocate(copy, "models/new box.obj"), "copy ID collision");
    std::stringstream stream;
    AssetManifest migrated;
    require(manifest.save(stream) && migrated.load(stream) && migrated.source(id) == "models/new box.obj",
        "manifest migration lost identity");
    std::istringstream broken("assets-v1 1\ninvalid x");
    require(!migrated.load(broken) && migrated.source(copy) == "models/box.obj", "failed load corrupted manifest");
    for (const auto* path : {"C:/outside.obj", "a/../C:/outside.obj", "a/../D:local.obj", "./D:/x.obj"}) {
        require(manifest.registerSource(path).empty() && !manifest.relocate(id, path),
            "drive name survived manifest normalization");
        std::istringstream invalid(std::string("assets-v1 1\n") + id + " " + path);
        require(!migrated.load(invalid) && migrated.source(id) == "models/new box.obj",
            "invalid path replaced a valid manifest");
    }
    const auto original = subresourceKeys("model", "mesh", {"A","B"});
    const auto reordered = subresourceKeys("model", "mesh", {"B","A","C","C",""});
    require(original[0] == reordered[1] && original[1] == reordered[0] && reordered[2].empty() &&
        reordered[3].empty() && reordered[4].empty(), "ambiguous mesh matched by array index");
}

void verifyVersions() {
    const fs::path dir = "model-import-test";
    AssetManifest manifest;
    const auto id = manifest.registerSource("test.obj");
    const auto create = [](const fs::path& folder, char factor, char red) {
        fs::create_directories(folder);
        std::ofstream(folder / "test.obj") << "mtllib test.mtl\no Stable\nv 0 0 0\nv 1 0 0\nv 0 1 0\nusemtl M\nf 1 2 3\n";
        std::ofstream(folder / "test.mtl") << "newmtl M\nKd 0." << factor << " 0 0\nmap_Kd test.ppm\n";
        std::ofstream(folder / "test.ppm", std::ios::binary) << "P6\n1 1\n255\n" << red << "ab";
    };
    const auto load = [&](const fs::path& folder) {
        auto data = importModelAsset(ModelSource{(folder / manifest.source(id)).generic_string(), id});
        require(data && data->model->version.dependencies.size() == 3, "missing OBJ, MTL or texture snapshot");
        return data->model->version;
    };
    create(dir, '5', 'a');
    const auto original = load(dir);
    create(dir / "migrated", '5', 'a');
    const auto moved = load(dir / "migrated");
    require(original.key == moved.key && original.content == moved.content, "project root changed version");
    create(dir, '6', 'a');
    const auto material = load(dir);
    create(dir, '6', 'b');
    const auto texture = load(dir);
    require(original.content != material.content && material.content != texture.content &&
        original.key == texture.key, "same-length dependency edit missed");
}

// 保留真实的 accessor 和缓冲布局，让随库 Assimp 自行生成匿名网格及 primitive 的名称。
void verifyImportedKeys(const fs::path& fixtures) {
    const auto bytes = readImageBytes((fixtures / "packed.gltf").string());
    std::string prefix(bytes.begin(), bytes.end());
    prefix.resize(prefix.find(R"("materials":)"));
    prefix += R"("materials":[{"name":"Packed"},{"name":"Other"}],"meshes":[)";
    const auto primitive = [](int material) {
        return R"({"attributes":{"POSITION":0},"indices":1,"material":)" + std::to_string(material) + "}";
    };
    const auto mesh = [&](int material, bool named) {
        const std::string name = named ? (material ? R"("name":"Right",)" : R"("name":"Left",)") : "";
        return "{" + name + R"("primitives":[)" + primitive(material) + "]}";
    };
    const auto path = fs::path("model-import-test") / "reorder.gltf";
    for (bool reverse : {false, true}) for (int mode = 0; mode < 3; ++mode) {
        std::string json = prefix;
        if (mode == 1) {
            json += R"({"name":"Named","primitives":[)" + primitive(reverse) + "," + primitive(!reverse) +
                R"(]}],"nodes":[{"mesh":0}],"scenes":[{"nodes":[0]}],"scene":0})";
        } else {
            json += mesh(reverse, mode == 2) + "," + mesh(!reverse, mode == 2) +
                R"(],"nodes":[{"mesh":0},{"mesh":1}],"scenes":[{"nodes":[0,1]}],"scene":0})";
        }
        std::ofstream(path) << json;
        const auto data = importModelAsset(path.generic_string());
        require(data && data->model->meshes.size() == 2, "missing reordered primitives");
        const auto& model = *data->model;
        for (std::size_t i = 0; i < 2; ++i) {
            const auto& key = model.version.meshKeys.at(i);
            if (mode != 2) require(key.empty(), "generated Assimp index became a stable ID");
            else {
                const auto expected = model.meshes[i]->material->name == "Packed" ? "Left" : "Right";
                require(key == subresourceKeys(model.version.key, "mesh", {expected}).front(),
                    "named mesh key followed array index");
            }
        }
    }
}

void verifyUVs(const fs::path& fixtures) {
    const auto file = (fixtures / "two_uv.gltf").generic_string();
    for (bool flip : {true, false}) {
        auto data = importModelAsset(ModelSource{file, {}, {flip}});
        require(data && data->model->meshes.size() == 1, "missing two-UV fixture");
        const auto& mesh = *data->model->meshes.front();
        require(mesh.hasTexCoords && mesh.hasTexCoords1 && mesh.vertices.size() == 3, "UV sets lost during import");
        // Assimp 读取 glTF 时先翻转 V，默认导入选项再次翻转，两套坐标必须一致处理。
        for (const auto& vertex : mesh.vertices)
            require(vertex.texCoords == glm::vec2(.125f, flip ? .25f : .75f) &&
                vertex.texCoords1 == glm::vec2(.625f, flip ? .75f : .25f), "wrong UV set or orientation");
    }
}

void verifySamplers(const fs::path& fixtures) {
    const auto file = (fixtures / "uv_sampler.gltf").generic_string();
    const auto data = importModelAsset(file);
    require(data && data->bindings.size() == 3 && data->images.size() == 1, "texture aliases lost or decoded twice");
    const auto& material = data->model->meshes.front()->material->material;
    require(material.baseColorUV.set == 1 && material.emissiveUV.set == 0, "import ignored per-slot UV selection");
    for (const auto& binding : data->bindings) {
        const auto& sampler = binding.sampler;
        if (binding.slot == &Material::diffuseMap) {
            require(binding.srgb && sampler.minFilter == TexelFilter::Nearest &&
                sampler.magFilter == TexelFilter::Nearest && sampler.mipmapMode == MipmapMode::None &&
                sampler.addressMode == SamplerAddressMode::ClampToEdge && sampler.wrapV() == SamplerAddressMode::Repeat,
                "wrong base sampler");
        } else {
            require(binding.srgb == (binding.slot == &Material::emissiveMap) &&
                sampler.minFilter == TexelFilter::Linear && sampler.magFilter == TexelFilter::Linear &&
                sampler.mipmapMode == MipmapMode::Linear && sampler.addressMode == SamplerAddressMode::Repeat &&
                sampler.wrapV() == SamplerAddressMode::MirroredRepeat, "wrong emissive or occlusion sampler");
        }
    }
}

void verifyEmbedded(const fs::path& fixtures) {
    auto data = importModelAsset((fixtures / "packed.gltf").generic_string());
    require(data && data->model->root && data->model->transformedNodeCount &&
        data->model->meshes.size() == 1 && data->images.size() == 1, "incomplete CPU model");
    const auto alias = importModelAsset(ModelSource{(fixtures / "./packed.gltf").generic_string(), {}, {false}});
    require(alias && alias->model->version.key != data->model->version.key &&
        alias->model->version.content == data->model->version.content, "UV option contaminated content identity");
    bool embeddedDependency = false;
    for (const auto& dependency : data->model->version.dependencies)
        embeddedDependency |= dependency.uri.find("embedded:") == 0 && dependency.available &&
            dependency.digest == contentDigest(data->images.begin()->second.embedded);
    require(embeddedDependency, "embedded image digest missing");
    const auto& mesh = *data->model->meshes.front();
    require(!mesh.hasTexCoords1, "single UV mesh advertised UV1");
    require(mesh.vertices.front().texCoords.y != alias->model->meshes.front()->vertices.front().texCoords.y,
        "import option did not reach Assimp");
    require(!mesh.resource && mesh.vertices.size() == 3 && mesh.indices.size() == 3 &&
        mesh.material && !mesh.material->material.normalMap, "unexpected device resource or missing geometry");
    // glTF 复用同一个 PNG 作为颜色、法线和金属粗糙度。解码产物共享，上传编码由槽位决定。
    const auto& [source, image] = *data->images.begin();
    require(!image.embeddedName.empty() && !image.embedded.empty() && image.decoded.pixels &&
        image.decoded.width == 1 && image.decoded.height == 1, "embedded image missing after importer destruction");
    const auto again = decodeImage(image.embedded.data(), static_cast<int>(image.embedded.size()));
    require(again.pixels && again.pixels.get()[1] == 128 && image.decoded.pixels.get()[1] == 128,
        "embedded bytes did not survive importer");
    bool color = false, normal = false, packed = false;
    for (const auto& binding : data->bindings) {
        require(binding.source == source && data->model->materials.at(binding.materialIndex) == mesh.material,
            "slot refers to wrong source or material");
        color |= binding.slot == &Material::diffuseMap && binding.srgb;
        normal |= binding.slot == &Material::normalMap && !binding.srgb;
        packed |= binding.slot == &Material::metallicRoughnessMap && !binding.srgb;
    }
    require(color && normal && packed, "missing color or linear slot");
}

void verifyScheduledImport(const fs::path& fixtures) {
    const ModelSource source{(fixtures / "packed.gltf").generic_string()};
    auto expected = importModelAsset(source);
    require(expected != nullptr, "missing import reference");
    auto result = std::make_shared<ModelImportResult>();
    JobSystem manual({1, 0, 0});
    auto group = modelImportJobs(source, 42, JobPriority::Interactive, result);
    require(group.context.projectGeneration == 42 && group.priority == JobPriority::Interactive &&
        manual.submit(std::move(group)) && !manual.runOne(JobLane::CPU), "CPU work escaped I/O dependency");
    require(manual.runOne(JobLane::IO) && result->phase == ModelPhase::Reading &&
        manual.runOne(JobLane::CPU) && result->phase == ModelPhase::Decoding &&
        !manual.runOne(JobLane::CPU) && manual.runOne(JobLane::IO) && !result->complete &&
        manual.runOne(JobLane::CPU) && result->complete && result->phase == ModelPhase::WaitingForUpload &&
        result->imported && result->imported->model->version.content == expected->model->version.content,
        "incorrect import stage order");
    auto cancelled = std::make_shared<ModelImportResult>();
    require(manual.submit(modelImportJobs(source, 43, JobPriority::Background, cancelled)) &&
        manual.runOne(JobLane::IO), "initial read rejected");
    cancelled->cancellation.cancel();
    require(manual.runOne(JobLane::CPU) && cancelled->complete && !cancelled->imported &&
        !manual.runOne(JobLane::IO), "cancelled dependency continued");

    JobSystem pool({4, 2, 2});
    std::vector<std::shared_ptr<ModelImportResult>> results;
    for (int i = 0; i < 4; ++i) {
        results.push_back(std::make_shared<ModelImportResult>());
        require(pool.submit(modelImportJobs(source, 44, JobPriority::Background, results.back())),
            "parallel model rejected");
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    for (const auto& item : results) {
        while (!item->complete && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        require(item->complete && !item->error && item->imported &&
            item->imported->model->version.content == expected->model->version.content &&
            item->imported->model != expected->model, "parallel import mismatch");
    }
}

void verifyCompanions(const fs::path& fixtures) {
    const auto obj = importModelAsset((fixtures / "legacy.obj").generic_string());
    require(obj && !obj->model->meshes.empty() && obj->model->meshes.front()->material &&
        obj->model->meshes.front()->material->material.shininess == 20.f, "relative MTL was not read");

    // 从现有 glTF 派生伴随文件测试，外部二进制按夹具的三个 bufferView 排列。
    const auto bytes = readImageBytes((fixtures / "red.gltf").string());
    std::string text(bytes.begin(), bytes.end());
    const auto begin = text.find("data:application/octet-stream;base64,");
    require(begin != std::string::npos, "missing fixture buffer");
    text.replace(begin, text.find('"', begin) - begin, "buffers/triangle.bin");
    const fs::path dir = "model-import-test";
    fs::create_directories(dir / "buffers");
    const float attributes[] = {-.5f,-.5f,0, .5f,-.5f,0, 0,.5f,0, 0,0, 1,0, .5f,1};
    const unsigned short indices[] = {0,1,2};
    {
        std::ofstream binary(dir / "buffers/triangle.bin", std::ios::binary);
        binary.write(reinterpret_cast<const char*>(attributes), sizeof(attributes));
        binary.write(reinterpret_cast<const char*>(indices), sizeof(indices));
        std::ofstream model(dir / "triangle.gltf");
        model << text;
        require(model.good() && binary.good(), "could not create external buffer fixture");
    }
    const auto gltf = importModelAsset((dir / "triangle.gltf").generic_string());
    require(gltf && !gltf->model->meshes.empty() && gltf->model->meshes.front()->vertices.size() == 3,
        "external glTF buffer was not read");
    const auto& missing = gltf->images.at((dir / "missing-normal.png").generic_string());
    require(!missing.decoded.pixels && !missing.decoded.error.empty(), "missing normal map lost diagnostic");
}
}

int main(int argc, char** argv) try {
    require(argc == 2, "expected fixture directory");
    verifyManifest();
    verifyVersions();
    verifyImportedKeys(argv[1]);
    verifyUVs(argv[1]);
    verifySamplers(argv[1]);
    verifyEmbedded(argv[1]);
    verifyCompanions(argv[1]);
    verifyScheduledImport(argv[1]);
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
