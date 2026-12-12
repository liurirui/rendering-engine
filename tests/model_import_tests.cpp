#include <Assets/ModelImporter.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

using namespace realtimerenderingengine;
namespace fs = std::filesystem;

namespace {
void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void verifyEmbedded(const fs::path& fixtures) {
    auto data = importModelAsset((fixtures / "packed.gltf").generic_string());
    require(data && data->model->root && data->model->transformedNodeCount &&
        data->model->meshes.size() == 1 && data->images.size() == 1, "incomplete CPU model");
    const auto& mesh = *data->model->meshes.front();
    require(!mesh.resource && mesh.vertices.size() == 3 && mesh.indices.size() == 3 &&
        mesh.material && !mesh.material->material.normalMap, "unexpected device resource or missing geometry");
    // glTF 复用同一个 PNG 作为颜色、法线和金属粗糙度。解码产物共享，上传编码由槽位决定。
    const auto& [source, image] = *data->images.begin();
    require(image.isEmbedded && !image.embedded.empty() && image.decoded.pixels &&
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
    verifyEmbedded(argv[1]);
    verifyCompanions(argv[1]);
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
