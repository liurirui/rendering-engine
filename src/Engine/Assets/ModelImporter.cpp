#include "ModelImporter.h"

#include "AssetTypes.h"
#include "GltfTextureTransform.h"
#include "MaterialSchema.h"
#include <Base/Logger.h>
#include <assimp/Importer.hpp>
#include <assimp/DefaultIOSystem.h>
#include <assimp/MemoryIOWrapper.h>
#include <assimp/postprocess.h>
#include <assimp/scene.h>
#include <assimp/pbrmaterial.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <filesystem>
#include <fstream>
#include <optional>
#include <set>
#include <string_view>

NAMESPACE_START

static std::string normalizePath(std::string path) {
    std::replace(path.begin(), path.end(), '\\', '/');
    return path;
}

static bool isGltfPath(const std::string& path) {
    const size_t extensionStart = path.find_last_of('.');
    if (extensionStart == std::string::npos) {
        return false;
    }

    std::string extension = path.substr(extensionStart);
    std::transform(extension.begin(), extension.end(), extension.begin(),
        [](unsigned char value) { return static_cast<char>(std::tolower(value)); });
    return extension == ".gltf" || extension == ".glb";
}

static glm::mat4 toGlmMatrix(const aiMatrix4x4& matrix) {
    // Assimp 与 GLM 的矩阵构造约定不同，必须显式按列传入，避免节点矩阵被转置。
    return glm::mat4(
        matrix.a1, matrix.b1, matrix.c1, matrix.d1,
        matrix.a2, matrix.b2, matrix.c2, matrix.d2,
        matrix.a3, matrix.b3, matrix.c3, matrix.d3,
        matrix.a4, matrix.b4, matrix.c4, matrix.d4);
}

static bool isIdentityMatrix(const glm::mat4& matrix) {
    const glm::mat4 identity(1.0f);
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            if (std::abs(matrix[column][row] - identity[column][row]) > 0.00001f) {
                return false;
            }
        }
    }
    return true;
}

using ImportedNodeNames = std::map<std::string_view, std::vector<ModelNodeIndex>>;

static std::shared_ptr<ModelNodeAsset> processNode(const aiNode* node, GltfNodeName sourceName,
    const ModelNodeAsset* parent, std::size_t siblingOccurrence, ModelAsset& modelAsset,
    const GltfInput& gltf, ImportedNodeNames& nodeNames) {
    auto nodeAsset = std::make_shared<ModelNodeAsset>();
    nodeAsset->name = sourceName.name;
    nodeAsset->localTransform = toGlmMatrix(node->mTransformation);
    nodeAsset->index = modelAsset.nodes.size();
    nodeAsset->parentIndex = parent ? parent->index : noModelNode;
    nodeAsset->gltfNodeIndex = sourceName.sourceIndex;
    if (sourceName.sourceIndex) {
        const auto& source = gltf.sourceNodes.at(*sourceName.sourceIndex);
        nodeAsset->morphWeightOverrides = source.morphWeightOverrides;
        nodeAsset->sourceRestTrs = source.restTrs;
    }
    nodeAsset->sourceNodePath = (parent ? parent->sourceNodePath : std::string{}) + "/" +
        std::to_string(sourceName.name.size()) + ":" + nodeAsset->name + ":" + std::to_string(siblingOccurrence);
    modelAsset.nodes.push_back(nodeAsset);
    // 名称表只在本次解析中使用。glTF 临时名称带源索引，公开树保留原显示名。
    nodeNames[std::string_view(node->mName.C_Str(), node->mName.length)].push_back(nodeAsset->index);
    if (!isIdentityMatrix(nodeAsset->localTransform)) {
        ++modelAsset.transformedNodeCount;
    }

    for (unsigned int i = 0; i < node->mNumMeshes; i++) {
        nodeAsset->meshIndices.push_back(node->mMeshes[i]);
    }

    std::map<std::string_view, std::size_t> occurrences;
    for (unsigned int i = 0; i < node->mNumChildren; i++) {
        const auto* child = node->mChildren[i];
        const auto childName = gltf.nodeName(std::string_view(child->mName.C_Str(), child->mName.length));
        nodeAsset->children.push_back(processNode(child, childName, nodeAsset.get(), occurrences[childName.name]++,
            modelAsset, gltf, nodeNames));
    }
    return nodeAsset;
}

static glm::vec3 toGlmVector(const aiVector3D& value) {
    return {value.x, value.y, value.z};
}

static bool finiteVector(const glm::vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

static bool finiteMatrix(const glm::mat4& value) {
    for (const auto column : {value[0], value[1], value[2], value[3]}) {
        if (!finiteVector(glm::vec3(column)) || !std::isfinite(column.w)) return false;
    }
    return true;
}

static bool importSkin(const aiMesh& source, const ModelAsset& model, const ImportedNodeNames& names,
    MeshAsset& mesh, MeshDeformation& deformation) {
    std::map<ModelNodeIndex, glm::mat4> bindings;
    std::vector<ModelNodeIndex> boneNodes;
    boneNodes.reserve(source.mNumBones);
    for (unsigned i = 0; i < source.mNumBones; ++i) {
        const auto& bone = *source.mBones[i];
        const auto match = names.find(bone.mName.C_Str());
        if (match == names.end() || match->second.size() != 1) {
            std::string candidates;
            if (match != names.end()) for (const auto node : match->second)
                candidates += " " + model.nodes[node]->sourceNodePath;
            Logger::Error("Cannot resolve skin joint. mesh=" + mesh.name + ", joint=" + bone.mName.C_Str() +
                ", candidatePaths=" + candidates);
            return false;
        }
        const auto node = match->second.front();
        const auto inverseBind = toGlmMatrix(bone.mOffsetMatrix);
        const auto [entry, inserted] = bindings.emplace(node, inverseBind);
        if (!finiteMatrix(inverseBind) || (!inserted && entry->second != inverseBind)) {
            Logger::Error("Invalid or conflicting inverse bind matrix. mesh=" + mesh.name +
                ", joint=" + model.nodes[node]->sourceNodePath);
            return false;
        }
        boneNodes.push_back(node);
    }
    if (bindings.size() > std::size_t((std::numeric_limits<std::uint16_t>::max)()) + 1) {
        Logger::Error("Skin joint count exceeds UInt16 vertex attribute. mesh=" + mesh.name);
        return false;
    }

    std::unordered_map<ModelNodeIndex, std::size_t> indices;
    for (const auto& [node, inverseBind] : bindings) {
        indices.emplace(node, deformation.joints.size());
        deformation.joints.push_back({node, inverseBind});
    }
    std::vector<std::vector<JointInfluence>> influences(mesh.vertices.size());
    for (unsigned i = 0; i < source.mNumBones; ++i) {
        const auto joint = indices.at(boneNodes[i]);
        const auto& bone = *source.mBones[i];
        for (unsigned j = 0; j < bone.mNumWeights; ++j) {
            const auto& weight = bone.mWeights[j];
            if (weight.mVertexId < influences.size())
                influences[weight.mVertexId].push_back({joint, weight.mWeight});
        }
    }
    for (std::size_t i = 0; i < influences.size(); ++i)
        packJointInfluences(mesh.vertices[i], influences[i], deformation.joints.size());
    mesh.hasSkin = true;
    return true;
}

static bool importMorphs(const aiMesh& source, MeshDeformation& deformation) {
    // 随库 Assimp 输出的是主网格属性的替换值。减去原值后保存局部增量，空流沿用主网格。
    const auto copyDeltas = [&](const aiVector3D* base, const aiVector3D* replacement, std::vector<glm::vec3>& deltas) {
        if (!replacement) return true;
        if (!base) return false;
        deltas.reserve(source.mNumVertices);
        for (unsigned i = 0; i < source.mNumVertices; ++i) {
            const auto delta = toGlmVector(replacement[i] - base[i]);
            if (!finiteVector(delta)) return false;
            deltas.push_back(delta);
        }
        return true;
    };
    for (unsigned i = 0; i < source.mNumAnimMeshes; ++i) {
        const auto& target = *source.mAnimMeshes[i];
        MeshMorphTarget shape;
        shape.name = target.mName.C_Str();
        shape.defaultWeight = target.mWeight;
        if (target.mNumVertices != source.mNumVertices || !std::isfinite(shape.defaultWeight) ||
            !copyDeltas(source.mVertices, target.mVertices, shape.positionDeltas) ||
            !copyDeltas(source.mNormals, target.mNormals, shape.normalDeltas) ||
            !copyDeltas(source.mTangents, target.mTangents, shape.tangentDeltas)) {
            Logger::Error("Invalid morph target or vertex stream. mesh=" + std::string(source.mName.C_Str()) +
                ", target=" + std::to_string(i));
            return false;
        }
        deformation.morphTargets.push_back(std::move(shape));
    }
    return true;
}

static AnimationBoundary importBoundary(aiAnimBehaviour behaviour) {
    switch (behaviour) {
    case aiAnimBehaviour_CONSTANT: return AnimationBoundary::Clamp;
    case aiAnimBehaviour_LINEAR: return AnimationBoundary::Extrapolate;
    case aiAnimBehaviour_REPEAT: return AnimationBoundary::Repeat;
    default: return AnimationBoundary::Rest;
    }
}

template<class Key, class Value>
static bool appendImportedTrack(ModelAnimationClip& clip, ModelNodeIndex node, AnimationProperty property,
    std::size_t components, const aiNodeAnim& channel, const Key* keys, unsigned count, double ticksPerSecond, Value valueOf) {
    if (count == 0) return true;
    if (!keys || count > std::vector<float>{}.max_size() / components) return false;
    ModelAnimationTrack track;
    track.node = node;
    track.property = property;
    // Assimp 提供已采样的节点值，没有源通道的插值或切线语义。
    track.interpolation = AnimationInterpolation::ImportedSamples;
    track.components = components;
    track.before = importBoundary(channel.mPreState);
    track.after = importBoundary(channel.mPostState);
    track.seconds.reserve(count);
    track.values.reserve(std::size_t(count) * components);
    for (unsigned i = 0; i < count; ++i) {
        const auto& key = keys[i];
        const auto seconds = key.mTime / ticksPerSecond;
        if (!std::isfinite(seconds) || (!track.seconds.empty() && seconds < track.seconds.back())) return false;
        const auto value = valueOf(key.mValue);
        for (std::size_t j = 0; j < components; ++j) {
            const auto component = value[static_cast<glm::length_t>(j)];
            if (!std::isfinite(component)) return false;
            track.values.push_back(component);
        }
        track.seconds.push_back(seconds);
    }
    clip.durationSeconds = (std::max)(clip.durationSeconds, track.seconds.back());
    clip.tracks.push_back(std::move(track));
    return true;
}

static void importAssimpAnimations(const aiScene& scene, ModelAsset& model, const ImportedNodeNames& names) {
    for (unsigned i = 0; i < scene.mNumAnimations; ++i) {
        const auto& source = *scene.mAnimations[i];
        const auto label = ", clip=" + std::string(source.mName.C_Str()) + ", path=" + model.sourcePath;
        const auto ticks = source.mTicksPerSecond;
        if (!std::isfinite(ticks) || ticks <= 0.0) {
            Logger::Warn("Animation missing a usable source tick rate" + label);
            continue;
        }
        if (source.mNumMeshChannels || source.mNumMorphMeshChannels) {
            Logger::Warn("Assimp mesh animation channel cannot be mapped to instance-local weights" + label);
            continue;
        }

        ModelAnimationClip clip;
        clip.name = source.mName.C_Str();
        const auto duration = source.mDuration / ticks;
        if (std::isfinite(duration)) clip.durationSeconds = (std::max)(0.0, duration);
        std::set<ModelNodeIndex> seen;
        const auto vector = [](const aiVector3D& value) { return toGlmVector(value); };
        const auto rotation = [](const aiQuaternion& value) { return glm::vec4(value.x, value.y, value.z, value.w); };
        bool valid = true;
        for (unsigned j = 0; j < source.mNumChannels; ++j) {
            const auto& channel = *source.mChannels[j];
            const auto node = names.find(channel.mNodeName.C_Str());
            if (node == names.end() || node->second.size() != 1 || !seen.insert(node->second.front()).second) {
                Logger::Warn("Skipping animation clip with unresolved or duplicate node. node=" +
                    std::string(channel.mNodeName.C_Str()) + label);
                valid = false;
                break;
            }
            const auto index = node->second.front();
            if (!appendImportedTrack(clip, index, AnimationProperty::Translation, 3, channel,
                channel.mPositionKeys, channel.mNumPositionKeys, ticks, vector) ||
                !appendImportedTrack(clip, index, AnimationProperty::Rotation, 4, channel,
                    channel.mRotationKeys, channel.mNumRotationKeys, ticks, rotation) ||
                !appendImportedTrack(clip, index, AnimationProperty::Scale, 3, channel,
                    channel.mScalingKeys, channel.mNumScalingKeys, ticks, vector)) {
                Logger::Warn("Skipping animation clip with invalid Assimp samples. node=" + model.nodes[index]->sourceNodePath + label);
                valid = false;
                break;
            }
        }
        if (valid && !clip.tracks.empty()) model.animations.push_back(std::move(clip));
    }
}

static std::shared_ptr<MeshAsset> processMesh(const aiMesh* mesh, ModelAsset& modelAsset, const ImportedNodeNames& names,
    GltfMeshSkin* gltfSkin, std::vector<MeshMorphTarget>* gltfMorphs) {
    // 只提取导入数据，不在 Assimp 遍历阶段创建 OpenGL buffer，保持 CPU 导入逻辑可复用。
    std::shared_ptr<MeshAsset> meshAsset(new MeshAsset());
    meshAsset->name = mesh->mName.C_Str();
    meshAsset->hasNormals = (mesh->mNormals != nullptr);
    meshAsset->hasTexCoords = (mesh->mTextureCoords[0] != nullptr);
    meshAsset->hasTexCoords1 = mesh->HasTextureCoords(1);
    meshAsset->hasTangents = (mesh->mTangents != nullptr && mesh->mBitangents != nullptr);

    for (unsigned int i = 0; i < mesh->mNumVertices; i++) {
        MeshVertex vertex{};
        vertex.position = glm::vec3(mesh->mVertices[i].x, mesh->mVertices[i].y, mesh->mVertices[i].z);
        vertex.normal = meshAsset->hasNormals ? glm::vec3(mesh->mNormals[i].x, mesh->mNormals[i].y, mesh->mNormals[i].z) : glm::vec3(0.0f, 1.0f, 0.0f);
        vertex.texCoords = meshAsset->hasTexCoords ? glm::vec2(mesh->mTextureCoords[0][i].x, mesh->mTextureCoords[0][i].y) : glm::vec2(0.0f);
        if (meshAsset->hasTexCoords1) {
            const auto& uv = mesh->mTextureCoords[1][i];
            vertex.texCoords1 = {uv.x, uv.y};
        }
        if (meshAsset->hasTangents) {
            vertex.tangent = glm::vec3(mesh->mTangents[i].x, mesh->mTangents[i].y, mesh->mTangents[i].z);
            vertex.bitangent = glm::vec3(mesh->mBitangents[i].x, mesh->mBitangents[i].y, mesh->mBitangents[i].z);
            // 切线与法线平行时，Assimp 正交化可能产生非有限值。沿用缺失切线的约定，
            // 让顶点着色器按变形后的法线构造正交基，保留同一网格中其他顶点的贴图方向。
            if (!finiteVector(vertex.tangent) || !finiteVector(vertex.bitangent)) {
                vertex.tangent = glm::vec3(0.f);
                vertex.bitangent = glm::vec3(0.f);
            }
        }
        meshAsset->vertices.push_back(vertex);
    }

    if (gltfMorphs && mesh->mNumAnimMeshes && gltfMorphs->size() != mesh->mNumAnimMeshes) {
        Logger::Error("glTF morph targets cannot be matched to imported mesh. mesh=" + meshAsset->name);
        return nullptr;
    }
    const bool hasSkin = gltfSkin ? !gltfSkin->joints.empty() : mesh->mNumBones != 0;
    if (hasSkin || mesh->mNumAnimMeshes || (gltfMorphs && !gltfMorphs->empty())) {
        auto deformation = std::make_shared<MeshDeformation>();
        if (hasSkin && gltfSkin) {
            deformation->joints = std::move(gltfSkin->joints);
            for (std::size_t i = 0; i < meshAsset->vertices.size(); ++i) {
                meshAsset->vertices[i].joints = gltfSkin->vertices[i].joints;
                meshAsset->vertices[i].weights = gltfSkin->vertices[i].weights;
            }
            meshAsset->hasSkin = true;
        } else if (hasSkin && !importSkin(*mesh, modelAsset, names, *meshAsset, *deformation)) return nullptr;
        if (gltfMorphs) {
            for (std::size_t i = 0; i < mesh->mNumAnimMeshes; ++i)
                (*gltfMorphs)[i].name = mesh->mAnimMeshes[i]->mName.C_Str();
            deformation->morphTargets = std::move(*gltfMorphs);
        } else if (!importMorphs(*mesh, *deformation)) return nullptr;
        meshAsset->deformation = std::move(deformation);
    }

    for (unsigned int i = 0; i < mesh->mNumFaces; i++) {
        const auto& face = mesh->mFaces[i];
        if (face.mNumIndices != 3) {
            Logger::Error("Expected triangular faces after triangulation. mesh=" + meshAsset->name);
            return nullptr;
        }
        for (unsigned int j = 0; j < face.mNumIndices; j++) {
            meshAsset->indices.push_back(face.mIndices[j]);
        }
    }

    if (mesh->mMaterialIndex < modelAsset.materials.size()) {
        meshAsset->material = modelAsset.materials[mesh->mMaterialIndex];
    }
    else {
        Logger::Warn("Mesh references an invalid source material index. mesh=" + meshAsset->name +
            ", materialIndex=" + std::to_string(mesh->mMaterialIndex));
    }
    return meshAsset;
}

static SamplerInfo importSampler(const aiMaterial& material, aiTextureType type, unsigned index) {
    SamplerInfo sampler;
    sampler.mipmapMode = MipmapMode::Linear;
    const auto address = [](aiTextureMapMode mode) {
        if (mode == aiTextureMapMode_Clamp) return SamplerAddressMode::ClampToEdge;
        if (mode == aiTextureMapMode_Mirror) return SamplerAddressMode::MirroredRepeat;
        return SamplerAddressMode::Repeat;
    };
    aiTextureMapMode u = aiTextureMapMode_Wrap, v = aiTextureMapMode_Wrap;
    material.Get(AI_MATKEY_MAPPINGMODE_U(type, index), u);
    material.Get(AI_MATKEY_MAPPINGMODE_V(type, index), v);
    sampler.addressMode = address(u);
    sampler.addressModeV = address(v);

    // 随库 Assimp 将 glTF 采样枚举存为四字节缓冲。未指定时沿用引擎线性过滤并生成 mip。
    unsigned mag = 0, min = 0;
    material.Get(AI_MATKEY_GLTF_MAPPINGFILTER_MAG(type, index), mag);
    material.Get(AI_MATKEY_GLTF_MAPPINGFILTER_MIN(type, index), min);
    if (mag == 9728) sampler.magFilter = TexelFilter::Nearest;
    switch (min) {
    case 9728: case 9729: sampler.mipmapMode = MipmapMode::None; break;
    case 9984: case 9985: sampler.mipmapMode = MipmapMode::Nearest; break;
    default: break;
    }
    if (min == 9728 || min == 9984 || min == 9986) sampler.minFilter = TexelFilter::Nearest;
    return sampler;
}

static void collectTexture(ModelImport& result, aiMaterial* mat, const aiScene* scene,
    TextureSlot slot, aiTextureType type, unsigned int index, const std::string& semanticName,
    std::string_view requestedImage) {
    const auto& sourcePath = result.model->sourcePath;
    const auto materialIndex = result.model->materials.size();
    MaterialUV uv;
    const auto bind = [&](const std::string& source, bool srgb) {
        // 同图源的备用绑定可能使用不同的 UV 和采样器，保留到变换校验与解码结束。
        result.bindings.push_back({materialIndex, slot, source, srgb, importSampler(*mat, type, index), uv,
            semanticName == "diffuse"});
    };
    const std::string directory = sourcePath.substr(0, sourcePath.find_last_of("/\\") + 1);
    const bool useSrgb = semanticName == "baseColor" || semanticName == "diffuse" ||
        semanticName == "emissive" || semanticName == "specular";
    aiString texturePath;
    unsigned int uvIndex = 0;
    if (mat->GetTexture(type, index, &texturePath, nullptr, &uvIndex) != AI_SUCCESS) {
        return;
    }

    // glTF 的专用属性不一定同步到 GetTexture 的通用 UV 索引。
    mat->Get(AI_MATKEY_GLTF_TEXTURE_TEXCOORD(type, index), uvIndex);
    uv.set = uvIndex;
    aiUVTransform transform;
    if (mat->Get(AI_MATKEY_UVTRANSFORM(type, index), transform) == AI_SUCCESS &&
        (std::abs(transform.mTranslation.x) > 1e-6f || std::abs(transform.mTranslation.y) > 1e-6f ||
         std::abs(transform.mScaling.x - 1.0f) > 1e-6f || std::abs(transform.mScaling.y - 1.0f) > 1e-6f ||
         std::abs(transform.mRotation) > 1e-6f)) {
        Logger::Warn("Skipping unsupported UV transform. model=" + sourcePath + ", semantic=" + semanticName);
        return;
    }
    std::string rawPath = normalizePath(texturePath.C_Str());
    if (rawPath.empty()) {
        return;
    }

    if (const aiTexture* embeddedTexture = scene->GetEmbeddedTexture(rawPath.c_str())) {
        if (embeddedTexture->mHeight == 0) {
            const unsigned char* data = reinterpret_cast<const unsigned char*>(embeddedTexture->pcData);
            const std::string key = "embedded:" + sourcePath + ":" + rawPath;
            if (embeddedTexture->mWidth > static_cast<unsigned int>((std::numeric_limits<int>::max)())) {
                Logger::Error("Embedded texture exceeds decoder input limits. key=" + key);
                return;
            }
            auto [entry, added] = result.images.try_emplace(key);
            entry->second.embeddedName = rawPath;
            if (added && data && embeddedTexture->mWidth && (requestedImage.empty() || requestedImage == rawPath))
                entry->second.embedded.assign(data, data + embeddedTexture->mWidth);
            bind(key, useSrgb);
            return;
        }
        Logger::Warn("Unsupported uncompressed embedded texture. path=" + rawPath);
        return;
    }

    std::string filename = rawPath;
    if (!filename.empty() && filename.front() != '/' && !(filename.size() > 1 && filename[1] == ':') && !directory.empty()) {
        filename = directory + filename;
    }
    filename = std::filesystem::path(filename).lexically_normal().generic_string();
    result.images.try_emplace(filename);
    bind(filename, useSrgb);
}

static std::shared_ptr<MaterialAsset> loadMaterial(aiMaterial* mat, const aiScene* scene, ModelImport& result,
    bool sourceIsGltf, std::string_view requestedImage) {
    std::shared_ptr<MaterialAsset> materialAsset(new MaterialAsset());
    materialAsset->name = mat->GetName().C_Str();
    Material& material = materialAsset->material;
    material.name = materialAsset->name;

    aiColor3D color;
    if (mat->Get(AI_MATKEY_COLOR_DIFFUSE, color) == AI_SUCCESS)
        material.diffuseColor = glm::vec3(color.r, color.g, color.b);
    if (mat->Get(AI_MATKEY_COLOR_EMISSIVE, color) == AI_SUCCESS)
        material.emissiveColor = glm::vec3(color.r, color.g, color.b);
    mat->Get(AI_MATKEY_OPACITY, material.opacity);
    int twoSided = 0;
    mat->Get(AI_MATKEY_TWOSIDED, twoSided);
    material.doubleSided = twoSided != 0;
    if (sourceIsGltf) {
        material.alphaMode = MaterialAlphaMode::Opaque;
        aiString mode;
        if (mat->Get(AI_MATKEY_GLTF_ALPHAMODE, mode) == AI_SUCCESS) {
            if (std::string(mode.C_Str()) == "MASK") material.alphaMode = MaterialAlphaMode::Mask;
            if (std::string(mode.C_Str()) == "BLEND") material.alphaMode = MaterialAlphaMode::Blend;
        }
        mat->Get(AI_MATKEY_GLTF_ALPHACUTOFF, material.alphaCutoff);
        mat->Get(AI_MATKEY_GLTF_TEXTURE_SCALE(aiTextureType_NORMALS, 0), material.normalScale);
        mat->Get(AI_MATKEY_GLTF_TEXTURE_STRENGTH(aiTextureType_AMBIENT_OCCLUSION, 0), material.occlusionStrength);
    }
    const auto collect = [&](TextureSlot slot, aiTextureType type, unsigned int index, const char* semantic) {
        collectTexture(result, mat, scene, slot, type, index, semantic, requestedImage);
    };
    // 仅对 glTF 来源识别旧版属性别名，解码失败时可继续尝试下一来源。
    if (sourceIsGltf)
        collect(&Material::diffuseMap, AI_MATKEY_GLTF_PBRMETALLICROUGHNESS_BASE_COLOR_TEXTURE, "baseColor");
    collect(&Material::diffuseMap, aiTextureType_BASE_COLOR, 0, "baseColor");
    collect(&Material::diffuseMap, aiTextureType_DIFFUSE, 0, "diffuse");
    collect(&Material::normalMap, aiTextureType_NORMALS, 0, "normal");
    if (mat->GetTextureCount(aiTextureType_HEIGHT) || mat->GetTextureCount(aiTextureType_AMBIENT))
        Logger::Warn("Legacy HEIGHT/AMBIENT maps are not reinterpreted as normal/reflection. material=" + material.name);
    collect(&Material::specularMap, aiTextureType_SPECULAR, 0, "specular");
    collect(&Material::aoMap, aiTextureType_AMBIENT_OCCLUSION, 0, "ao");
    if (sourceIsGltf) {
        collect(&Material::aoMap, aiTextureType_LIGHTMAP, 0, "ao");
        if (!mat->GetTextureCount(aiTextureType_AMBIENT_OCCLUSION))
            mat->Get(AI_MATKEY_GLTF_TEXTURE_STRENGTH(aiTextureType_LIGHTMAP, 0), material.occlusionStrength);
    }
    collect(&Material::emissiveMap, aiTextureType_EMISSIVE, 0, "emissive");

    // 只有源材质明确声明了金属度与粗糙度工作流时才启用它。
    // OBJ/MTL、DAE 和任意 FBX 属性都无法可靠地转换成 PBR 参数，因此沿用引擎默认值。
    bool hasMetallicFactor = false;
    bool hasRoughnessFactor = false;
    float value = 0.0f;
    if (mat->Get(AI_MATKEY_GLTF_PBRMETALLICROUGHNESS_METALLIC_FACTOR, value) == AI_SUCCESS) {
        material.metallic = value;
        hasMetallicFactor = true;
    }
    if (mat->Get(AI_MATKEY_GLTF_PBRMETALLICROUGHNESS_ROUGHNESS_FACTOR, value) == AI_SUCCESS) {
        material.roughness = value;
        hasRoughnessFactor = true;
    }

    const bool hasPbrTexture = mat->GetTextureCount(aiTextureType_METALNESS) > 0 ||
        mat->GetTextureCount(aiTextureType_DIFFUSE_ROUGHNESS) > 0;
    const bool usesMetallicRoughness = sourceIsGltf || hasMetallicFactor || hasRoughnessFactor || hasPbrTexture;

    if (usesMetallicRoughness) {
        material.workflow = MaterialWorkflow::MetallicRoughness;
        // glTF 缺省的这些因子均为 1.0。
        if (!hasMetallicFactor) {
            material.metallic = sourceIsGltf || mat->GetTextureCount(aiTextureType_METALNESS) > 0 ? 1.0f : 0.0f;
        }
        if (!hasRoughnessFactor) {
            material.roughness = 1.0f;
        }
        collect(&Material::metallicMap, aiTextureType_METALNESS, 0, "metallic");
        collect(&Material::roughnessMap, aiTextureType_DIFFUSE_ROUGHNESS, 0, "roughness");
        if (sourceIsGltf)
            collect(&Material::metallicRoughnessMap, AI_MATKEY_GLTF_PBRMETALLICROUGHNESS_METALLICROUGHNESS_TEXTURE, "metallicRoughness");

        aiColor4D baseColorFactor(1.0f, 1.0f, 1.0f, 1.0f);
        if (mat->Get(AI_MATKEY_GLTF_PBRMETALLICROUGHNESS_BASE_COLOR_FACTOR, baseColorFactor) == AI_SUCCESS) {
            material.diffuseColor = glm::vec3(baseColorFactor.r, baseColorFactor.g, baseColorFactor.b);
            material.opacity = baseColorFactor.a;
        }
    }
    else {
        // 仅在源材质确实声明旧版镜面反射与光泽度工作流时执行转换。
        // 这样既能保留旧资产的 PBR 外观，也能让只有漫反射信息的 OBJ 或 DAE 材质走默认路径。
        float shininess = 0.0f;
        const bool hasShininess = mat->Get(AI_MATKEY_SHININESS, shininess) == AI_SUCCESS;
        if (hasShininess || mat->GetTextureCount(aiTextureType_SPECULAR)) {
            if (hasShininess) material.workflow = MaterialWorkflow::SpecularGlossiness;
            material.metallic = 0.0f;

            if (hasShininess) {
                material.shininess = shininess;
                material.roughness = glm::clamp(glm::sqrt(2.0f / (shininess + 2.0f)), 0.04f, 1.0f);
            }

            aiColor3D color(1.0f, 1.0f, 1.0f);
            if (mat->Get(AI_MATKEY_COLOR_DIFFUSE, color) == AI_SUCCESS) {
                material.diffuseColor = glm::vec3(color.r, color.g, color.b);
            }
            if (mat->Get(AI_MATKEY_COLOR_SPECULAR, color) == AI_SUCCESS) {
                material.specularColor = glm::vec3(color.r, color.g, color.b);
            }
        }
    }

    return materialAsset;
}

bool fitsModelSnapshot(std::uintmax_t size) {
    return size > 0 && size <= EncodedImage{}.max_size() &&
        size <= static_cast<std::uintmax_t>((std::numeric_limits<std::streamsize>::max)());
}

EncodedImage readModelSnapshot(const std::string& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    const std::streamoff size = input.tellg();
    if (size <= 0) return {};
    if (!fitsModelSnapshot(static_cast<std::uintmax_t>(size))) {
        Logger::Error("Model dependency exceeds snapshot limits. path=" + path);
        return {};
    }
    EncodedImage bytes(static_cast<std::size_t>(size));
    if (!input.seekg(0).read(reinterpret_cast<char*>(bytes.data()), size)) bytes.clear();
    return bytes;
}

namespace {
// 单次导入内同一文件只读一次。Assimp 可重开主文件、MTL 和外部缓冲，流借用的字节到导入结束仍有效。
struct ModelFiles {
    struct Snapshot {
        EncodedImage bytes;
        std::optional<std::uint64_t> cachedDigest;

        // 摘要只在 CPU 阶段按需计算。外部图片与依赖表共享同一份不可变快照。
        std::uint64_t digest() {
            if (!cachedDigest) cachedDigest = contentDigest(bytes);
            return *cachedDigest;
        }
    };
    std::map<std::string, Snapshot> files;

    Snapshot& snapshot(const std::string& name) {
        const auto path = std::filesystem::absolute(name).lexically_normal().generic_string();
        auto [entry, added] = files.try_emplace(path);
        if (added) entry->second.bytes = readModelSnapshot(path);
        return entry->second;
    }

    const EncodedImage& read(const std::string& name) { return snapshot(name).bytes; }
};

class ModelIO final : public Assimp::DefaultIOSystem {
public:
    ModelIO(ModelFiles& files, const GltfInput& gltf) : files_(files), gltf_(gltf) {}
    std::string parserPath;
    bool Exists(const char* path) const override {
        return path && ((!parserPath.empty() && parserPath == path) || Assimp::DefaultIOSystem::Exists(path));
    }
    Assimp::IOStream* Open(const char* path, const char* mode) override {
        if (!path || !mode || mode[0] != 'r') return nullptr;
        if (!parserPath.empty() && parserPath == path)
            return new Assimp::MemoryIOStream(reinterpret_cast<const unsigned char*>(gltf_.parserBytes.data()),
                gltf_.parserBytes.size());
        const auto& bytes = files_.read(path);
        return bytes.empty() ? nullptr : new Assimp::MemoryIOStream(bytes.data(), bytes.size());
    }
    void Close(Assimp::IOStream* stream) override { delete stream; }
private:
    ModelFiles& files_;
    const GltfInput& gltf_;
};

// Assimp 持有 ModelIO 和场景。文件快照和 glTF 解析副本须在 importer 析构后才能释放。
struct ModelReader {
    bool sourceIsGltf = false;
    GltfInput gltf;
    Assimp::Importer importer;

    const aiScene* open(ModelFiles& files, const std::string& path) {
        auto* io = new ModelIO(files, gltf);
        importer.SetIOHandler(io);
        sourceIsGltf = isGltfPath(path);
        if (sourceIsGltf) {
            const auto directory = std::filesystem::path(path).parent_path();
            auto readBuffer = [&files, directory](const std::string& uri) -> const EncodedImage& {
                return files.read((directory / std::filesystem::u8path(uri)).generic_string());
            };
            if (!gltf.prepare(files.read(path), std::move(readBuffer))) {
                Logger::Error("Invalid glTF container or material. path=" + path);
                return nullptr;
            }
            // 无 BIN 的 GLB 走同目录文本入口，避免随库 Assimp 假定存在 BIN。
            if (!gltf.parserBytes.empty()) io->parserPath = gltf.useTextEntry ? path + ".gltf" : path;
        }
        // 只向 DLL 传递路径字节，字符串及其存储始终由调用方持有。
        const auto& importPath = io->parserPath.empty() ? path : io->parserPath;
        const auto* scene = importer.ReadFile(importPath.c_str(), 0);
        if (!scene || scene->mFlags & AI_SCENE_FLAGS_INCOMPLETE || !scene->mRootNode) {
            Logger::Error("Assimp model import failed. path=" + path + ", error=" + importer.GetErrorString());
            return nullptr;
        }
        return scene;
    }

    bool readMaterials(const aiScene& scene, const ModelSource& source,
        ModelImport& result, std::string_view requestedImage = {}) const;
};

// 随库 Assimp 会给匿名 glTF 对象及拆分的 primitive 生成序号。即使唯一也不能跨版本匹配。
// 真正的源名称若恰好具有相同形式，也保守地按歧义处理，原显示名称仍保留。
std::string stableGltfName(const std::string& name, const std::string& generatedPrefix) {
    const auto numericSuffix = [&](std::size_t start) {
        return start < name.size() && name.find_first_not_of("0123456789", start) == std::string::npos;
    };
    if (name.compare(0, generatedPrefix.size(), generatedPrefix) == 0 && numericSuffix(generatedPrefix.size())) return {};
    const auto dash = name.rfind('-');
    if (dash != std::string::npos && numericSuffix(dash + 1)) return {};
    return name;
}

void describeVersion(ModelImport& result, const ModelSource& source, ModelFiles& files) {
    auto& model = *result.model;
    auto& version = model.version;
    version.key = source.key();
    version.assetId = source.id;
    version.options = source.options;
    const auto path = std::filesystem::absolute(source.path).lexically_normal();
    for (auto& [filename, snapshot] : files.files) {
        const std::filesystem::path file(filename);
        const auto relative = file.lexically_relative(path.parent_path());
        const auto uri = file == path ? "source" : "file:" + (relative.empty() ? filename : relative.generic_string());
        version.dependencies.push_back({uri, snapshot.digest(), !snapshot.bytes.empty()});
    }
    for (const auto& [name, image] : result.images) {
        if (!image.embeddedName.empty()) {
            const auto uri = "embedded:" + image.embeddedName;
            version.dependencies.push_back({uri, image.digest, !image.embedded.empty()});
        }
    }
    version.content = dependencyDigest(version.dependencies);
    std::vector<std::string> meshes, materials;
    const bool gltf = isGltfPath(source.path);
    if (gltf) {
        const auto markGenerated = [](auto&& self, ModelNodeAsset& node) -> void {
            node.generatedName = stableGltfName(node.name, "nodes_").empty();
            for (const auto& child : node.children) self(self, *child);
        };
        markGenerated(markGenerated, *model.root);
    }
    for (const auto& mesh : model.meshes)
        meshes.push_back(gltf ? stableGltfName(mesh->name, "meshes_") : mesh->name);
    for (const auto& material : model.materials)
        materials.push_back(gltf ? stableGltfName(material->name, "materials_") : material->name);
    version.meshKeys = subresourceKeys(version.key, "mesh", meshes);
    version.materialKeys = subresourceKeys(version.key, "material", materials);
    std::unordered_map<const MaterialAsset*, std::string> keys;
    for (std::size_t i = 0; i < materials.size(); ++i)
        keys.emplace(model.materials[i].get(), version.materialKeys[i]);
    for (std::size_t i = 0; i < meshes.size(); ++i) {
        auto& mesh = *model.meshes[i];
        mesh.meshKey = version.meshKeys[i];
        if (mesh.material) mesh.materialKey = keys.at(mesh.material.get());
    }
}

// 单图请求仍核对材质声明和 glTF 变换，只复制指定引用的压缩数据。
bool ModelReader::readMaterials(const aiScene& scene, const ModelSource& source,
    ModelImport& result, std::string_view requestedImage) const {
    auto& materials = result.model->materials;
    // 随库 Assimp 在 glTF 材质表末尾追加匿名默认材质。仅在没有网格引用时省去尾项，
    // 保持其余材质索引不变，未指定材质的 primitive 仍可使用默认材质。
    auto materialCount = scene.mNumMaterials;
    if (sourceIsGltf && materialCount && scene.HasMeshes()) {
        const auto last = materialCount - 1;
        if (scene.mMaterials[last]->GetName().length == 0 &&
            std::none_of(scene.mMeshes, scene.mMeshes + scene.mNumMeshes,
                [last](const aiMesh* mesh) { return mesh->mMaterialIndex == last; }))
            --materialCount;
    }
    materials.reserve(materialCount);
    for (unsigned int i = 0; i < materialCount; ++i) {
        if (!gltf.materials.empty()) {
            // 前缀占用 aiString 的固定容量。若可能被截断，不能把短名当成稳定身份发布。
            const auto name = scene.mMaterials[i]->GetName();
            if (name.length >= sizeof(name.data) - 1) {
                Logger::Error("Tagged glTF material name too long. path=" + source.path);
                return false;
            }
        }
        materials.push_back(loadMaterial(scene.mMaterials[i], &scene, result, sourceIsGltf, requestedImage));
    }
    if (sourceIsGltf && !gltf.applyMaterialExtensions(result, source.options.flipUVs)) return false;
    // 扩展可覆盖原始坐标集，所以最后才判定是否可用。
    auto& bindings = result.bindings;
    bindings.erase(std::remove_if(bindings.begin(), bindings.end(), [&](const auto& binding) {
        if (binding.uv.set <= 1) return false;
        Logger::Warn("Skipping unsupported texture UV" + std::to_string(binding.uv.set) +
            ". model=" + source.path + ", material=" + std::to_string(binding.materialIndex) + ", image=" + binding.source);
        return true;
    }), bindings.end());
    return true;
}

bool parseModel(const ModelSource& source, ModelImport& result, ModelFiles& files) {
    const auto& path = source.path;
    ModelReader reader;
    const auto* scene = reader.open(files, path);
    if (!scene) return false;
    const auto& gltf = reader.gltf;
    const unsigned int baseFlags = aiProcess_Triangulate |
        aiProcess_GenSmoothNormals |
        (source.options.flipUVs ? aiProcess_FlipUVs : 0u) |
        aiProcess_CalcTangentSpace;
    const unsigned int staticFlags = aiProcess_JoinIdenticalVertices | aiProcess_ImproveCacheLocality | aiProcess_OptimizeMeshes;

    bool deformed = scene->HasAnimations() || !gltf.sourceNodes.empty();
    for (unsigned i = 0; i < scene->mNumMeshes && !deformed; ++i)
        deformed = scene->mMeshes[i]->HasBones() || scene->mMeshes[i]->mNumAnimMeshes != 0;

    // 形变网格保留源顶点和面对应关系。静态资产仍一次启用原有的完整后处理集合。
    scene = reader.importer.ApplyPostProcessing(baseFlags | (deformed ? 0u : staticFlags));
    if (!scene) {
        Logger::Error("Assimp model postprocessing failed. path=" + path + ", error=" + reader.importer.GetErrorString());
        return false;
    }

    auto& modelAsset = result.model;
    modelAsset->sourcePath = normalizePath(path);
    modelAsset->version.projectSourceVersion = modelImporterVersion();
    ImportedNodeNames names;
    const auto* originalRoot = scene->mRootNode;
    modelAsset->root = processNode(originalRoot,
        gltf.nodeName(std::string_view(originalRoot->mName.C_Str(), originalRoot->mName.length)),
        nullptr, 0, *modelAsset, gltf, names);
    std::vector<GltfMeshSkin> gltfSkins;
    std::vector<std::vector<MeshMorphTarget>> gltfTargets;
    if (reader.sourceIsGltf) {
        std::vector<std::size_t> vertexCounts;
        vertexCounts.reserve(scene->mNumMeshes);
        for (unsigned i = 0; i < scene->mNumMeshes; ++i) vertexCounts.push_back(scene->mMeshes[i]->mNumVertices);
        if (!gltf.readSkins(*modelAsset, vertexCounts, gltfSkins)) return false;
        if (!gltf.readMorphTargets(*modelAsset, vertexCounts, gltfTargets)) return false;
    }
    if (!reader.readMaterials(*scene, source, result)) return false;
    modelAsset->meshes.reserve(scene->mNumMeshes);
    for (unsigned int i = 0; i < scene->mNumMeshes; ++i) {
        auto mesh = processMesh(scene->mMeshes[i], *modelAsset, names, reader.sourceIsGltf ? &gltfSkins[i] : nullptr,
            reader.sourceIsGltf ? &gltfTargets[i] : nullptr);
        if (!mesh) return false;
        modelAsset->meshes.push_back(std::move(mesh));
    }
    if (reader.sourceIsGltf && !gltf.readMeshSettings(*modelAsset)) return false;
    for (auto& mesh : modelAsset->meshes) {
        if (!mesh->rebuildGeometry()) {
            Logger::Error("Cannot build triangle acceleration data. mesh=" + mesh->name);
            return false;
        }
    }
    if (reader.sourceIsGltf) {
        if (!gltf.readAnimations(*modelAsset)) return false;
    } else importAssimpAnimations(*scene, *modelAsset, names);
    Logger::Info("Model imported. path=" + modelAsset->sourcePath +
        ", meshes=" + std::to_string(modelAsset->meshes.size()) +
        ", materials=" + std::to_string(modelAsset->materials.size()) +
        ", transformedNodes=" + std::to_string(modelAsset->transformedNodeCount) +
        ", animations=" + std::to_string(modelAsset->animations.size()));
    return true;
}

struct ImportSteps {
    explicit ImportSteps(ModelSource input) : source(std::move(input)) {}
    ModelSource source;
    ModelFiles files;
    std::unique_ptr<ModelImport> result;

    void readSource() { files.read(source.path); }

    void parse() {
        result = std::make_unique<ModelImport>();
        // Assimp 解析时临时发现的 MTL 与外部缓冲仍由其同步 I/O 回调按需读入。
        if (!parseModel(source, *result, files)) result.reset();
    }

    void readImages() {
        if (!result) return;
        for (const auto& [path, image] : result->images)
            if (image.embeddedName.empty()) files.read(path);
    }

    std::unique_ptr<ModelImport> decode();
};

// 缺图或内容错误允许尝试同槽的下一来源。分配失败须中止本批，以便重试。
bool decodeModelImage(const std::string& name, const EncodedImage& bytes, ModelImage& image) {
    if (bytes.size() > (std::numeric_limits<int>::max)())
        image.decoded.error = "encoded image exceeds decoder input limit";
    else image.decoded = decodeImage(bytes.data(), static_cast<int>(bytes.size()));
    if (image.decoded.pixels) return true;
    if (image.decoded.allocationFailed) {
        Logger::Error("Model texture allocation failed. source=" + name);
        return false;
    }
    Logger::Warn("Model texture unavailable. source=" + name + ", reason=" + image.decoded.error);
    return true;
}

// 绑定按材质连续排列，只需在最近一个材质的已选槽中查找。
bool slotAlreadyBound(const std::vector<ModelTextureBinding>& selected, const ModelTextureBinding& binding) {
    for (auto it = selected.rbegin(); it != selected.rend() && it->materialIndex == binding.materialIndex; ++it)
        if (it->slot == binding.slot) return true;
    return false;
}

std::unique_ptr<ModelImport> ImportSteps::decode() {
    if (!result) return {};
    // 所有图源都参与版本计算，包括 UV 无效或优先级较低、最终不用解码的图。
    std::unordered_map<const ModelImage*, const EncodedImage*> pending;
    for (auto& [name, image] : result->images) {
        if (image.embeddedName.empty()) {
            auto& snapshot = files.snapshot(name);
            image.digest = snapshot.digest();
            pending.emplace(&image, &snapshot.bytes);
        } else {
            image.digest = contentDigest(image.embedded);
            pending.emplace(&image, &image.embedded);
        }
    }

    // pending 只在本轮借用快照。多个槽可引用同一来源，解码失败也只尝试一次。
    std::vector<ModelTextureBinding> selected;
    for (const auto& binding : result->bindings) {
        if (slotAlreadyBound(selected, binding)) continue;
        auto& image = result->images.at(binding.source);
        if (auto it = pending.find(&image); it != pending.end()) {
            if (!decodeModelImage(binding.source, *it->second, image)) return {};
            pending.erase(it);
        }
        if (!image.decoded.pixels) continue;
        if (auto uv = materialUVSlot(binding.slot))
            result->model->materials.at(binding.materialIndex)->material.*uv = binding.uv;
        selected.push_back(binding);
    }
    result->bindings = std::move(selected);
    describeVersion(*result, source, files);
    return std::move(result);
}
}

EncodedImage extractEmbeddedImage(const std::string& path, const std::string& reference, EncodedImage bytes) {
    if (bytes.empty() || reference.empty()) return {};
    ModelFiles files;
    files.files.emplace(std::filesystem::absolute(path).lexically_normal().generic_string(),
        ModelFiles::Snapshot{std::move(bytes)});
    ModelReader reader;
    const auto* scene = reader.open(files, path);
    if (!scene) return {};
    // 必须匹配材质中实际出现的完整引用，不能让 Assimp 按文件名或编号前缀匹配到别的图。
    ModelImport result;
    result.model->sourcePath = normalizePath(path);
    if (!reader.readMaterials(*scene, ModelSource{path}, result, reference)) return {};
    for (auto& [key, image] : result.images)
        if (image.embeddedName == reference) return std::move(image.embedded);
    return {};
}

std::unique_ptr<ModelImport> importModelAsset(const ModelSource& source) {
    ImportSteps steps(source);
    steps.readSource();
    steps.parse();
    steps.readImages();
    return steps.decode();
}

JobGroup modelImportJobs(ModelSource source, std::uint64_t generation, JobPriority priority,
    const std::shared_ptr<ModelImportResult>& result) {
    auto steps = std::make_shared<ImportSteps>(std::move(source));
    JobGroup group;
    group.context = {generation, result->cancellation};
    group.priority = priority;
    group.tasks = {
        {JobLane::IO, {}, [steps, result](const auto&) {
            result->phase = ModelPhase::Reading;
            steps->readSource();
        }},
        {JobLane::CPU, {0}, [steps, result](const auto&) {
            result->phase = ModelPhase::Decoding;
            steps->parse();
        }},
        {JobLane::IO, {1}, [steps](const auto&) { steps->readImages(); }},
        {JobLane::CPU, {2}, [steps, result](const auto&) { result->imported = steps->decode(); }}
    };
    group.completed = [result](const JobContext&, std::exception_ptr error) {
        result->error = error;
        if (result->imported) result->phase = ModelPhase::WaitingForUpload;
        result->complete.store(true, std::memory_order_release);
    };
    return group;
}

NAMESPACE_END
