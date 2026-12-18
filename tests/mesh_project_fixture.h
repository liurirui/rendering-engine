#pragma once

#include <Application/ProjectDocument.h>
#include <Assets/AssetTypes.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>

namespace realtimerenderingengine {

template<class Context>
void verifyMeshProject(Context& context) {
    namespace fs = std::filesystem;
    const auto check = [](bool ok, const char* message) {
        if (!ok) throw std::runtime_error(message);
    };
    const auto read = [](const fs::path& path) {
        std::ifstream in(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    const auto write = [&](const fs::path& path, const std::string& bytes) {
        std::ofstream(path, std::ios::binary) << bytes;
        check(read(path) == bytes, "could not prepare mesh project test data");
    };
    const auto folder = fs::path("logs/material-regression") / newPersistentId();
    fs::create_directories(folder);
    {
        // 宿主只靠文件头选择预设。旧版也允许带转义的引号和跨行空白，正文留给 open 校验。
        const auto probe = folder / "preset.renderproj";
        for (int version = 1; version <= 4; ++version) {
            write(probe, "render-project-v" + std::to_string(version) + "\r\n \"a\\\"b\" invalid-body");
            check(ProjectDocument::filePreset(probe) == "a\"b", "legacy or escaped preset probe failed");
        }
        for (const auto* bad : {"", "render-project-v5 \"panel\"", "render-project-v4 panel",
            "render-project-v4 \"panel", "render-project-v4 \"\""}) {
            write(probe, bad);
            check(!ProjectDocument::filePreset(probe), "invalid project header accepted");
        }
        // 即使前几个字节足够读取预设，限制仍按整个文件计算，恰好 32 MiB 可探测。
        write(probe, "render-project-v4 \"panel\" 0\n");
        constexpr auto limit = 32u * 1024u * 1024u;
        fs::resize_file(probe, limit);
        check(ProjectDocument::filePreset(probe) == "panel", "project size limit was not inclusive");
        fs::resize_file(probe, limit + 1);
        check(!ProjectDocument::filePreset(probe), "oversized project passed preset probe");
        fs::remove(probe);
        check(!ProjectDocument::filePreset(probe), "missing project passed preset probe");
    }
    const auto path = folder / "mesh.renderproj";
    const auto source = folder / "image.gltf";
    // 给节点明确名称，排除匿名节点键中的版本保护，单独检验网格源版本。
    auto gltf = read("tests/fixtures/uv_sampler.gltf");
    const auto meshKey = gltf.find(R"("mesh": 0)");
    check(meshKey != std::string::npos, "missing mesh in UV fixture");
    gltf.insert(meshKey, R"("name": "Imported", )");
    write(source, gltf);

    // 两对槽各自共用基础材质，四槽共用几何。低细节级只绘制右半边的面 1。
    const glm::vec3 y(0, 1, 0), z(0, 0, 1), red(1, 0, 0);
    const auto preset = [&](Scene& scene, AssetManager& assets, bool changed = false) -> SceneNode& {
        MeshAsset data;
        data.hasNormals = data.hasTexCoords = data.hasTexCoords1 = true;
        data.vertices = {
            {{-.8f, -.4f, 0}, y, {0, 0}}, {{-.2f, -.4f, 0}, y, {1, 0}}, {{-.5f, .4f, 0}, y, {0, 1}},
            {{ .2f, -.4f, 0}, y, {0, 0}}, {{ .8f, -.4f, 0}, y, {1, 0}}, {{ .5f, .4f, 0}, y, {0, 1}}
        };
        if (changed) data.vertices[0].position.x = -.9f;
        data.indices = {0, 1, 2, 3, 4, 5};
        data.materials.emplace("paint", std::make_shared<MaterialAsset>());
        data.materials.emplace("stone", std::make_shared<MaterialAsset>());
        data.primitives = {{"front", "paint", {{{0, 6}}, {{3, 3}}}}, {"back", "stone", {{{0, 6}}}}};
        const auto geometry = assets.loadProceduralMesh("preset:panel", data);
        check(geometry && geometry->resource, "mesh project fixture upload failed");
        auto node = std::make_unique<SceneNode>("Panel");
        auto& mounted = *node;
        for (const auto& part : geometry->primitives) {
            for (int i = 0; i < 2; ++i) {
                auto mesh = std::make_unique<Mesh>();
                mesh->source = geometry;
                mesh->primitiveId = part.id;
                mesh->materialSlot = part.materialSlot;
                mesh->materialAsset = geometry->materials.at(part.materialSlot);
                mesh->publishGeometry(geometry);
                node->addMesh(std::move(mesh));
            }
        }
        check(scene.attach(std::move(node)), "mesh project preset attachment failed");
        return mounted;
    };
    {
        AssetManager assets(context, folder.generic_string());
        Scene scene("save mesh");
        auto& node = preset(scene, assets);
        ProjectDocument project(scene, assets, "panel");
        auto& history = project.history();
        const auto imported = assets.loadModelAsset(source.filename().string());
        check(imported && project.attachModel(*imported), "mesh project model attachment failed");
        auto& a = *node.findMesh(0);
        auto& b = *node.findMesh(1);
        {
            // 文档从预设复制登记表再追加模型。复制后仍须拒绝一个槽对应多键、一个材质对应多键及反向冲突。
            ProjectMaterials presetBindings;
            const auto& paint = a.originalMaterialAsset()->material;
            check(presetBindings.bind(scene, a, "a", "paint", paint), "could not register preset slot");
            auto section = presetBindings;
            auto& c = *node.findMesh(2);
            check(!section.bind(scene, a, "another", "paint", paint) &&
                !section.bind(scene, b, "b", "other", paint) &&
                !section.bind(scene, c, "c", "paint", paint) &&
                section.bind(scene, b, "b", "paint", paint) &&
                section.bind(scene, c, "c", "stone", c.originalMaterialAsset()->material),
                "copied material bindings lost slot or asset identity");
        }
        const auto replacement = imported->meshes.front()->material;
        const auto shared = MaterialTarget::capture(scene, a, MaterialScope::Shared).value();
        const auto local = MaterialTarget::capture(scene, a, MaterialScope::Instance).value();
        check(editMaterial(history, scene, shared, {{"roughness", .375f}}) &&
            editMaterial(history, scene, local, {{"baseColor", red}, {"map.emissive", MaterialTexture{}}}) &&
            setMeshMaterial(history, scene, a, replacement) && setMeshMaterial(history, scene, b, replacement),
            "mesh project material edits failed");
        const auto edit = [&](Mesh& mesh, MeshEditScope scope, unsigned face) {
            return editMeshBasis(history, scene, assets, mesh, scope, MeshBasisMode::Normals, face);
        };
        check(edit(a, MeshEditScope::Shared, 0) && edit(*node.findMesh(2), MeshEditScope::Instance, 1) &&
            edit(*node.findMesh(3), MeshEditScope::Instance, 1) && setMeshLod(history, scene, a, 1) &&
            isolateMesh(history, scene, a) && node.swapMeshes(0, 3) && project.save(path) && history.canUndo(),
            "could not save reordered mesh slots");
    }
    const auto saved = read(path);
    check(saved.rfind("render-project-v4 ", 0) == 0 && saved.find("\nmeshes 1 5 3\n") != std::string::npos &&
        saved.find("\nmaterials 2 3 5\n") != std::string::npos, "unexpected mesh project sections or alias counts");
    {
        AssetManager assets(context, folder.generic_string());
        Scene scene("changed mesh");
        auto& node = preset(scene, assets, true);
        ProjectDocument project(scene, assets, "panel");
        check(setMeshVisible(project.history(), scene, *node.findMesh(0), false) && !project.open(path) &&
            project.status().find("Mesh source mismatch at preset/5:Panel/") != std::string::npos &&
            scene.getRootChildren().size() == 1 &&
            !node.findMesh(0)->visible && project.history().undo(scene), "changed preset accepted stale mesh edits");
    }
    {
        AssetManager assets(context, folder.generic_string());
        Scene scene("reopen mesh");
        auto& node = preset(scene, assets);
        auto& a = *node.findMesh(0);
        auto& b = *node.findMesh(1);
        auto& c = *node.findMesh(2);
        auto& d = *node.findMesh(3);
        ProjectDocument project(scene, assets, "panel");
        auto& history = project.history();
        check(setMeshVisible(history, scene, a, false), "could not prime mesh project history");
        const auto revision = scene.meshEditRevision();
        const auto unchanged = [&] {
            return scene.getRootChildren().size() == 1 && !a.visible && b.visible && !a.lod &&
                a.geometryAsset() == a.source && !a.hasMaterialBindingOverride() && !a.hasMaterialOverrides() &&
                a.resolvedMaterial().roughness == 1.f && scene.meshEditRevision() == revision && history.canUndo();
        };
        // 文件仍能导入，节点名、模型 URI 和几何不变，只有源摘要改变。
        write(source, gltf + ' ');
        check(!project.open(path) && project.status().find("Mesh source mismatch at instance/") != std::string::npos &&
            unchanged(),
            "changed model source rebound mesh edits");
        write(source, gltf);
        const auto invalid = folder / "invalid.renderproj";
        const auto rejectField = [&](const std::string& field, const std::string& replacement) {
            auto bad = saved;
            const auto offset = bad.find(field);
            check(offset != std::string::npos, "missing mesh field in negative fixture");
            bad.replace(offset, field.size(), replacement);
            write(invalid, bad);
            check(!project.open(invalid) && unchanged(), "invalid mesh field changed live state");
        };
        rejectField("meshes 1 5 3\n", "meshes 1 5 -1\n");
        rejectField("group 1 1 ", "group 0 1 ");
        rejectField("group 1 1 ", "group 1 4097 ");
        const auto group = saved.find("group 1 1 ");
        rejectField(saved.substr(group, saved.find('\n', group) - group), "group 1 1 0");
        check(project.status().find("Mesh group source mismatch at preset/5:Panel/0") != std::string::npos,
            "group source mismatch did not identify its first slot");
        rejectField(" 1 1 1\n", " 1 2 1\n");
        rejectField(" 1 1 1\n", " 1 1 4\n");
        auto broken = saved;
        const std::string operation = "basis 0 6 1 0";
        check(broken.find(operation) != std::string::npos, "missing absolute face in mesh edit");
        broken.replace(broken.find(operation), operation.size(), "basis 0 6 2 0");
        write(invalid, broken);
        check(!project.open(invalid) && unchanged() &&
            project.status().find("Invalid mesh edit") != std::string::npos,
            "out-of-range face lost its diagnostic, left temporary objects or changed history");
        // 换成另一个已登记的原材质键，当前绑定仍合法。即使几何段全部通过，也不能发布半份项目。
        broken = saved;
        const std::string original = R"(slot "preset/5:Panel/0" "preset/5:Panel/0")";
        check(broken.find(original) != std::string::npos, "missing original material key");
        broken.replace(broken.find(original), original.size(), R"(slot "preset/5:Panel/0" "preset/5:Panel/2")");
        write(invalid, broken);
        check(!project.open(invalid) && unchanged(), "incorrect original material key accepted after mesh replay");
        check(project.open(path) && !history.canUndo() && !history.canRedo() && scene.getRootChildren().size() == 2 &&
            scene.meshEditRevision() != revision, "mesh project retry failed or retained stale history");

        const auto& imported = *scene.getMeshNodes().at(1)->getMeshes().front();
        check(a.originalMaterialAsset() == b.originalMaterialAsset() && a.hasMaterialBindingOverride() &&
            a.effectiveMaterialAsset() == imported.effectiveMaterialAsset() && b.effectiveMaterialAsset() == a.effectiveMaterialAsset() &&
            a.resolvedMaterial().diffuseColor == red && !a.resolvedMaterial().emissiveMap &&
            b.resolvedMaterial().emissiveMap && !b.hasMaterialOverrides(), "material alias or explicit null lost on reopen");
        check(a.geometryAsset() != a.source && a.geometryAsset() == b.geometryAsset() && a.resource == b.resource &&
            c.geometryAsset() != d.geometryAsset() && c.geometryAsset() != a.geometryAsset() && d.geometryAsset() != a.geometryAsset() &&
            a.geometryAsset()->vertices[0].normal == z && a.geometryAsset()->vertices[3].normal == y &&
            c.geometryAsset()->vertices[0].normal == z && c.geometryAsset()->vertices[3].normal == z &&
            d.geometryAsset()->vertices[0].normal == z && d.geometryAsset()->vertices[3].normal == z,
            "geometry replay merged independent copies or split a shared edit");
        const auto hit = scene.pickRay({.5, 0, 2}, {0, 0, -1});
        check(a.visible && !b.visible && !c.visible && !d.visible && !imported.visible && a.lod == 1 &&
            a.range == MeshRange{3, 3} && !scene.pickRay({-.5, 0, 2}, {0, 0, -1}) &&
            hit && hit->node == node.getId() && hit->slot == a.slotId() && hit->face == 1,
            "mesh visibility, LOD or picking changed on reopen");
        check(setMeshMaterial(history, scene, a, a.originalMaterialAsset()) && a.resolvedMaterial().roughness == .375f &&
            a.resolvedMaterial().diffuseColor == red && setMeshLod(history, scene, a, 0) && history.undo(scene),
            "unused original material lost its shared edits");

        // 在已有实例上比较磁盘文件和已发布版本，保存与重开都要指明源文件。
        write(source, gltf + ' ');
        check(!project.save(path) && read(path) == saved &&
            project.status().find("Model source changed at image.gltf") != std::string::npos &&
            !project.open(path) && project.status().find("Model source changed at image.gltf") != std::string::npos &&
            history.canUndo() && history.canRedo(), "changed model did not identify the source file");
        write(source, gltf);

        // 第一个候选上传成功后拒绝第二个，不能发布候选或丢掉当前撤销与重做分支。
        const auto geometry = a.geometryAsset();
        const auto before = scene.meshEditRevision();
        const auto live = assets.getMeshResourceStats().liveResources;
        context.afterGeometry = [&] { context.rejectClone = true; };
        check(!project.open(path) && !context.afterGeometry && !context.rejectClone &&
            project.status().find("Geometry rebuild or upload failed at preset/5:Panel/2") != std::string::npos &&
            scene.meshEditRevision() == before && assets.getMeshResourceStats().liveResources == live &&
            a.geometryAsset() == geometry && b.geometryAsset() == geometry && !a.hasMaterialBindingOverride() &&
            history.redo(scene) && !a.lod && history.undo(scene) && a.lod == 1 && history.undo(scene) &&
            a.hasMaterialBindingOverride(), "partial geometry replay changed live state or history");
        auto replacement = std::make_unique<Mesh>(d);
        check(node.removeMesh(3), "could not remove old slot");
        node.addMesh(std::move(replacement));
        check(!node.findMesh(3) && !project.open(path) && !project.save(path) && read(path) == saved,
            "replacement slot impersonated an original project binding");
    }
}

} // 命名空间 realtimerenderingengine 结束
