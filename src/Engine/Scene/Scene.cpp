#include "Scene.h"
#include <Base/Camera.h>
#include <Assets/AssetManager.h>
#include <Assets/AssetTypes.h>
#include <Assets/MeshResource.h>
#include <Base/Logger.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <stdexcept>
#include <tuple>
#include <utility>
NAMESPACE_START

namespace {
std::uint64_t nextSceneInstanceId() {
	static std::atomic<std::uint64_t> next{1};
	return next.fetch_add(1, std::memory_order_relaxed);
}

template<class Visitor>
void visitSubtree(SceneNode& node, const Visitor& visit) {
	visit(node);
	for (const auto& child : node.getChildren()) {
		visitSubtree(*child, visit);
	}
}
}

Scene::Scene(const std::string& sceneName)
	: root_(std::make_unique<SceneNode>(sceneName)), instanceId_(nextSceneInstanceId()) {
	root_->sceneRoot_ = true;
	nodesById_.emplace(root_->getId(), root_.get());
}

static bool hasRenderContent(const SceneNode& node, bool includeComponents) {
	return !node.getMeshes().empty() || (includeComponents && (node.getFogMedium() || node.getLight()));
}

std::vector<SceneNode*> Scene::updateAndCollectVisibleRenderNodes() {
	std::vector<SceneNode*> visible;
	updateWorldTransform(*root_, glm::mat4(1.f), false, &visible);
	return visible;
}

void Scene::collectRenderNodes(SceneNode* node, std::vector<SceneNode*>& objects, bool visibleOnly, bool includeComponents) {
	if (visibleOnly && !node->isVisibleSelf()) return;
	if (hasRenderContent(*node, includeComponents)) objects.push_back(node);
	for (const auto& child : node->getChildren()) {
		collectRenderNodes(child.get(), objects, visibleOnly, includeComponents);
	}
}

std::vector<SceneNode*> Scene::getMeshNodes() const {
	std::vector<SceneNode*> objects;
	collectRenderNodes(root_.get(), objects, false, false);
	return objects;
}

std::vector<SceneNode*> Scene::getVisibleMeshNodes() const {
	std::vector<SceneNode*> objects;
	collectRenderNodes(root_.get(), objects, true, false);
	return objects;
}

std::vector<SceneNode*> Scene::getVisibleRenderNodes() const {
	std::vector<SceneNode*> objects;
	collectRenderNodes(root_.get(), objects, true, true);
	return objects;
}

bool Scene::isVisibleInHierarchy(const SceneNode* node) const {
	for (auto* ancestor = node; ancestor; ancestor = ancestor->getParent()) {
		if (!ancestor->isVisibleSelf()) return false;
		if (ancestor == root_.get()) return true;
	}
	return false;
}

bool Scene::owns(const SceneNode* node) const {
	return node && findNode(node->getId()) == node;
}

bool Scene::attach(std::unique_ptr<SceneNode>&& node, SceneNode* parent) {
	if (!parent) parent = root_.get();
	if (!node || node->sceneRoot_ || node->getParent() || !owns(parent)) return false;
	auto& subtree = *node;
	try {
		visitSubtree(subtree, [this](SceneNode& entry) {
			nodesById_.emplace(entry.getId(), &entry);
			if (entry.modelPlayback_) playbackRoots_.emplace(entry.getId(), &entry);
		});
		parent->linkChild(std::move(node));
	} catch (...) {
		// 向索引或父节点的子节点数组分配空间时都可能失败，此时所有权仍在调用方。
		unindexSubtree(subtree);
		throw;
	}
	subtree.transform_.dirty_ = true;
	visitSubtree(subtree, [this](SceneNode& entry) { syncSampledLocal(entry); });
	return true;
}

bool Scene::moveBefore(SceneNode& node, SceneNode& sibling) {
    auto* parent = node.getParent();
    if (!parent || parent != sibling.getParent() || !owns(&node) || !owns(&sibling)) return false;
    auto& children = parent->children_;
    const auto index = [&](SceneNode& item) {
        return std::find_if(children.begin(), children.end(), [&](const auto& child) { return child.get() == &item; });
    };
    const auto from = index(node);
    const auto to = index(sibling);
    if (from < to) std::rotate(from, from + 1, to);
    else if (to < from) std::rotate(to, from, from + 1);
    return true;
}

bool Scene::reparent(SceneNode* node, SceneNode* parent) {
	if (!parent) parent = root_.get();
	if (!node || node == root_.get() || !owns(node) || !owns(parent)) return false;

	for (auto* ancestor = parent; ancestor; ancestor = ancestor->getParent()) {
		if (ancestor == node) return false;
	}
	auto* previousParent = node->getParent();
	if (previousParent != parent) {
		// 先分配空间再解除原父子关系，分配失败时原场景树仍然完整。
		auto& destination = parent->children_.emplace_back();
		destination = previousParent->unlinkChild(node);
		node->parent_ = parent;
		node->transform_.dirty_ = true;
		visitSubtree(*node, [this](SceneNode& entry) { syncSampledLocal(entry); });
		if (node->modelRoot_) node->markMotionDiscontinuity();
	}
	return true;
}

std::unique_ptr<SceneNode> Scene::copySubtree(const SceneNode& source) const {
    if (!owns(&source) || &source == root_.get()) return {};
    std::unordered_map<SceneNode::Id, SceneNode*> copies;
    const auto clone = [&](auto&& self, const SceneNode& node) -> std::unique_ptr<SceneNode> {
        auto result = std::make_unique<SceneNode>(node.name_);
        copies.emplace(node.id_, result.get());
        result->visible_ = node.visible_;
        result->pickable_ = node.pickable_;
        result->modelInstanceRoot_ = node.modelInstanceRoot_;
        result->light_ = node.light_;
        result->fogMedium_ = node.fogMedium_;
        // 采样局部矩阵由 attach 从新播放器同步，不复制旧姿态的借用指针。
        result->transform_.SetSourceLocalMatrix(node.transform_.GetSourceLocalMatrix());
        result->transform_.setLocalPosition(node.transform_.localPosition());
        result->transform_.setLocalRotation(node.transform_.localRotation());
        result->transform_.setLocalScale(node.transform_.localScale());
        result->nextSlot_ = node.nextSlot_;
        for (const auto& mesh : node.meshes_) {
            auto slot = std::make_unique<Mesh>(*mesh);
            if (mesh->materialInstance) slot->publishMaterialOverrides(mesh->materialInstance->overrides);
            result->meshes_.push_back(std::move(slot));
        }
        for (const auto& child : node.children_) result->linkChild(self(self, *child));
        return result;
    };
    auto result = clone(clone, source);
    for (auto [id, copy] : copies) {
        const auto& node = *findNode(id);
        if (!node.modelRoot_) continue;
        const auto root = copies.find(node.modelRoot_);
        if (root == copies.end() || !modelPlaybackRoot(node)) return {};
        copy->modelRoot_ = root->second->id_;
        copy->modelNode_ = node.modelNode_;
        if (!node.modelPlayback_) continue;
        // 只读姿态可共享，后续换片和播放时各自发布新姿态。
        copy->modelPlayback_ = std::make_unique<ModelPlayback>(*node.modelPlayback_);
        for (auto& target : copy->modelPlayback_->nodes_) {
            const auto it = copies.find(target);
            if (it == copies.end()) return {};
            target = it->second->id_;
        }
    }
    return result;
}

Scene::Hierarchy Scene::hierarchy() const {
    Hierarchy result;
    result.reserve(nodesById_.size() - 1);
    const auto visit = [&](auto&& self, const SceneNode& parent, SceneNode::Id id) -> void {
        for (const auto& child : parent.children_) {
            result.push_back({child->id_, id});
            self(self, *child, child->id_);
        }
    };
    visit(visit, *root_, 0);
    return result;
}

bool Scene::setHierarchy(const Hierarchy& links) {
    if (links.size() != nodesById_.size() - 1) return false;
    // 每个对象只对应一个新位置。先算出各父节点需要的容量，原树此时仍拥有全部子对象。
    struct Position {
        SceneNode* node;
        SceneNode* parent;
        std::size_t children = 0;
        bool changed = false;
        std::unique_ptr<SceneNode> owned;
    };
    std::unordered_map<SceneNode*, Position> positions;
    positions.emplace(root_.get(), Position{root_.get(), nullptr});
    std::vector<Position*> order;
    order.reserve(links.size());
    for (const auto& link : links) {
        auto* node = findNode(link.node);
        auto* parent = link.parent ? findNode(link.parent) : root_.get();
        if (!node || node == root_.get() || !parent || (link.parent && parent == root_.get())) return false;
        if (node->modelRoot_ && node->modelRoot_ != node->id_ && node->parent_ != parent) return false;
        auto [item, inserted] = positions.emplace(node, Position{node, parent});
        if (!inserted) return false;
        order.push_back(&item->second);
    }
    for (auto* entry : order) {
        ++positions.at(entry->parent).children;
        // 限制递归遍历深度，同时拒绝自环和多节点环。
        std::size_t depth = 0;
        for (auto* p = entry->node; p; p = positions.at(p).parent)
            if (++depth > 257) return false;
    }
    for (auto& [node, entry] : positions) node->children_.reserve(entry.children);

    // 以下仅移动所有权，不经过 detach，不改变槽世代或播放器的来源绑定。
    for (auto& [node, entry] : positions) {
        for (auto& child : node->children_) positions.at(child.get()).owned = std::move(child);
        node->children_.clear();
    }
    for (auto* entry : order) {
        entry->parent->children_.push_back(std::move(entry->owned));
        auto& node = *entry->node;
        if (node.parent_ != entry->parent) {
            entry->changed = true;
            node.parent_ = entry->parent;
            node.transform_.dirty_ = true;
        }
    }
    for (auto* entry : order) {
        if (entry->changed) entry->node->markMotionDiscontinuity();
    }
    return true;
}

std::unique_ptr<SceneNode> Scene::detach(SceneNode* node) {
	if (!node || node == root_.get() || !owns(node)) return {};
	auto detached = node->getParent()->unlinkChild(node);
	unindexSubtree(*detached);
	visitSubtree(*detached, [](SceneNode& entry) {
        entry.transform_.setSampledLocal(nullptr);
        // 撤销后可重新挂回同一子树。旧拖放和换图请求不得跨越离场再入场。
        for (const auto& mesh : entry.getMeshes()) ++mesh->materialBindingRevision_;
    });
	return detached;
}

void Scene::unindexSubtree(SceneNode& node) {
	visitSubtree(node, [this](SceneNode& entry) {
		if (entry.modelPlayback_) playbackRoots_.erase(entry.getId());
		nodesById_.erase(entry.getId());
	});
}

SceneNode* Scene::findNode(SceneNode::Id id) const {
	const auto found = nodesById_.find(id);
	return found == nodesById_.end() ? nullptr : found->second;
}

std::unique_ptr<SceneNode> Scene::instantiateModel(const ModelAsset& asset) {
    if (!asset.root) return {};
    const auto owned = asset.weak_from_this().lock();
    const bool canDeform = !asset.animations.empty() || std::any_of(asset.meshes.begin(), asset.meshes.end(),
        [](const auto& mesh) { return mesh && bool(mesh->deformation); });
    if (!owned || !canDeform) return instantiateModelNode(*asset.root, asset, nullptr);

    auto pose = sampleModelPose(asset);
    if (!pose || pose->nodes.empty()) {
        Logger::Error("Cannot initialize imported model pose. path=" + asset.sourcePath);
        return instantiateModelNode(*asset.root, asset, nullptr);
    }
    std::vector<SceneNode*> playbackNodes(pose->nodes.size(), nullptr);
    auto root = instantiateModelNode(*asset.root, asset, &playbackNodes);
    std::vector<SceneNode::Id> ids;
    ids.reserve(playbackNodes.size());
    for (auto* node : playbackNodes) {
        if (!node) {
            Logger::Error("Cannot bind model pose to runtime nodes. path=" + asset.sourcePath);
            return root;
        }
        ids.push_back(node->getId());
    }
    root->modelPlayback_ = std::unique_ptr<ModelPlayback>(new ModelPlayback(owned,
        std::make_shared<const ModelPose>(std::move(*pose)), std::move(ids)));
    for (std::size_t i = 0; i < playbackNodes.size(); ++i) {
        playbackNodes[i]->modelRoot_ = root->getId();
        playbackNodes[i]->modelNode_ = i;
    }
    return root;
}

const SceneNode* Scene::modelPlaybackRoot(const SceneNode& node) const {
    if (!node.modelRoot_) return nullptr;
    for (const auto* parent = &node; parent; parent = parent->getParent())
        if (parent->getId() == node.modelRoot_) return parent;
    return nullptr;
}

const ModelPlayback* Scene::modelPlayback(SceneNode::Id id) const {
    const auto* node = findNode(id);
    const auto* root = node ? modelPlaybackRoot(*node) : nullptr;
    return root ? root->modelPlayback_.get() : nullptr;
}

SceneNode::Id Scene::modelPlaybackRootId(SceneNode::Id id) const {
    const auto* node = findNode(id);
    const auto* root = node ? modelPlaybackRoot(*node) : nullptr;
    return root && root->modelPlayback_ ? root->getId() : SceneNode::Id{};
}

std::optional<ModelMeshAttachment> Scene::modelMorphAttachment(SceneNode::Id id, Mesh::SlotId slot) const {
    const auto* node = findNode(id);
    const auto* root = node ? modelPlaybackRoot(*node) : nullptr;
    if (!root || !root->modelPlayback_) return {};
    const auto* mesh = node->findMesh(slot);
    if (!mesh || !mesh->modelAttachment_ || !mesh->source || !mesh->source->deformation ||
        mesh->source->deformation->morphTargets.empty()) return {};
    const auto& weights = root->modelPlayback_->pose()->nodes[node->modelNode_].morphWeights;
    const auto index = *mesh->modelAttachment_;
    if (index >= weights.size() || weights[index].size() != mesh->source->deformation->morphTargets.size()) return {};
    return ModelMeshAttachment{node->modelNode_, index};
}

SceneNode* Scene::findModelNode(SceneNode::Id root, std::size_t sourceIndex) const {
    const auto* owner = findNode(root);
    const auto* playback = owner ? owner->modelPlayback_.get() : nullptr;
    if (!playback || sourceIndex >= playback->nodes_.size()) return nullptr;
    auto* node = findNode(playback->nodes_[sourceIndex]);
    return node && modelPlaybackRoot(*node) == owner ? node : nullptr;
}

void Scene::syncSampledLocal(SceneNode& node) {
    const auto* root = modelPlaybackRoot(node);
    const auto* matrix = root ? &root->modelPlayback_->pose_->nodes[node.modelNode_].local : nullptr;
    node.transform_.setSampledLocal(matrix);
}

void Scene::applyModelPose(SceneNode& root) {
    for (auto id : root.modelPlayback_->nodes_)
        if (auto* node = findNode(id)) syncSampledLocal(*node);
}

bool Scene::setModelPlayback(SceneNode::Id id, ModelPlaybackState next) {
    auto* node = findNode(id);
    auto* playback = node ? node->modelPlayback_.get() : nullptr;
    if (!playback) return false;
    const auto previous = playback->pose();
    if (!playback->publish(std::move(next))) return false;
    if (previous != playback->pose()) {
        applyModelPose(*node);
        node->markMotionDiscontinuity();
    }
    return true;
}

bool Scene::samplePlaybackAt(SceneNode::Id id, double seconds) {
    auto* node = findNode(id);
    if (!node || !node->modelPlayback_ || !std::isfinite(seconds) || seconds < 0.) return false;
    auto& player = *node->modelPlayback_;
    auto sample = player.state_;
    if (sample.sample.first) sample.sample.first->seconds = seconds;
    if (sample.sample.second) sample.sample.second->seconds = seconds;
    auto candidate = player;
    if (!candidate.publish(std::move(sample))) return false;
    player.pose_ = std::move(candidate.pose_);
    player.capturePose_ = true;
    applyModelPose(*node);
    node->markMotionDiscontinuity();
    return true;
}

std::optional<Scene::PreparedPlayback> Scene::preparePlayback(SceneNode::Id id, std::optional<ModelPlaybackState> state) {
    auto* node = findNode(id);
    if (!node || !node->modelPlayback_) return {};
    auto candidate = std::make_unique<ModelPlayback>(*node->modelPlayback_);
    if (state && !candidate->publish(std::move(*state))) return {};
    return PreparedPlayback(id, std::move(candidate));
}

bool Scene::publishPlayback(PreparedPlayback&& candidate) {
    auto* node = findNode(candidate.root_);
    if (!node || !node->modelPlayback_ || !candidate.value_ ||
        node->modelPlayback_->asset_ != candidate.value_->asset_ ||
        node->modelPlayback_->nodes_ != candidate.value_->nodes_) return false;
    node->modelPlayback_.swap(candidate.value_);
    candidate.root_ = 0;
    applyModelPose(*node);
    node->markMotionDiscontinuity();
    return true;
}

bool Scene::stepModelPlayback(SceneNode::Id id, double elapsedSeconds) {
    auto* node = findNode(id);
    return node && node->modelPlayback_ && stepPlayback(*node, elapsedSeconds);
}

bool Scene::stepPlayback(SceneNode& node, double elapsedSeconds) {
    auto& playback = *node.modelPlayback_;
    const auto previous = playback.pose();
    bool wrapped = false;
    if (!playback.step(elapsedSeconds, wrapped)) return false;
    if (previous != playback.pose()) applyModelPose(node);
    if (wrapped) node.markMotionDiscontinuity();
    return true;
}

std::size_t Scene::advanceModelPlaybacks(double elapsedSeconds, SceneNode::Id frozenRoot) {
    std::size_t advanced = 0;
    for (const auto& [id, node] : playbackRoots_) {
        const auto& playback = *node->modelPlayback_;
        if (id == frozenRoot || !playback.state().playing) continue;
        const auto previous = playback.pose();
        if (stepPlayback(*node, elapsedSeconds) && previous != playback.pose()) ++advanced;
    }
    return advanced;
}

std::optional<MeshPose> Scene::modelMeshPose(const SceneNode& node, const Mesh& mesh) const {
    if (!owns(&node) || node.findMesh(mesh.slotId()) != &mesh) return {};
    return meshPoseForMember(node, mesh);
}

std::optional<MeshPose> Scene::meshPoseForMember(const SceneNode& node, const Mesh& mesh, ModelMatrices* matrices) const {
    const auto& geometry = mesh.geometryAsset();
    if (!geometry || !geometry->deformation || !mesh.modelAttachment_) return {};
    const auto* root = modelPlaybackRoot(node);
    if (!root) return {};
    const auto& playback = *root->modelPlayback_;
    const auto& sourceNode = *playback.asset_->nodes[node.modelNode_];
    const auto attachment = *mesh.modelAttachment_;
    if (attachment >= sourceNode.meshIndices.size() || playback.asset_->meshes[sourceNode.meshIndices[attachment]] != mesh.source)
        return {};
    const auto& weights = playback.pose_->nodes[node.modelNode_].morphWeights[attachment];
    const auto& deformation = *geometry->deformation;
    const auto modelFromNode = [&](const SceneNode& entry) {
        glm::dmat4 model(1.);
        for (const auto* current = &entry; ; current = current->getParent()) {
            // 绑定表通常先列父骨骼。遇到同一播放根下算过的祖先，只补齐它到当前关节的一段。
            if (matrices && current->modelRoot_ == root->getId()) {
                const auto found = matrices->transforms.find(current);
                if (found != matrices->transforms.end()) {
                    if (current == &entry) return found->second;
                    model = found->second * model;
                    break;
                }
            }
            if (current == root) {
                // 根的源矩阵包含导入轴向和单位。排除场景放置，避免远离原点时丢失局部的关节位移。
                model = glm::dmat4(playback.pose_->nodes[root->modelNode_].local) * model;
                break;
            }
            model = glm::dmat4(current->getTransform().getLocalMatrix()) * model;
        }
        if (matrices) matrices->transforms.emplace(&entry, model);
        return model;
    };
    const auto meshTransform = modelFromNode(node);
    // 同一角色的衣物、盔甲等可能各自保存一份相同的绑定。关节顺序和逆绑定矩阵都要匹配。
    const bool cacheSkin = matrices && !deformation.joints.empty() && deformation.morphTargets.empty() && weights.empty();
    if (cacheSkin && matrices->root == root && matrices->meshTransform == meshTransform) {
        const auto& cached = matrices->skin->joints;
        const auto sameJoint = [](const MeshJoint& a, const MeshJoint& b) {
            return a.node == b.node && a.inverseBind == b.inverseBind;
        };
        if (std::equal(cached.begin(), cached.end(), deformation.joints.begin(), deformation.joints.end(), sameJoint))
            return MeshPose{matrices->palette, {}};
    }
    std::vector<glm::dmat4> joints;
    joints.reserve(deformation.joints.size());
    for (const auto& binding : deformation.joints) {
        const auto* joint = findModelNode(root->getId(), binding.node);
        if (!joint) return {};
        joints.push_back(modelFromNode(*joint));
    }
    auto pose = makeMeshPose(deformation, meshTransform, joints, weights);
    if (cacheSkin && pose) {
        matrices->root = root;
        matrices->skin = &deformation;
        matrices->meshTransform = meshTransform;
        matrices->palette = pose->joints;
    }
    return pose;
}

const MeshResource* Mesh::gpuResource() const {
    const auto& geometry = geometryAsset();
    return geometry ? geometry->resource.get() : nullptr;
}

bool Mesh::hasSkinBinding() const {
    const auto& geometry = geometryAsset();
    return modelAttachment_ && geometry && geometry->hasSkin && geometry->deformation &&
        !geometry->deformation->joints.empty();
}

const MeshPrimitive* Mesh::matchedPrimitive() const {
    const auto& geometry = geometryAsset();
    if (!geometry || primitiveId.empty() || (range && !range->valid(geometry->indices.size()))) return nullptr;
    const auto* part = geometry->primitive(primitiveId);
    if (!part || part->materialSlot != materialSlot || lod >= part->levels.size()) return nullptr;
    return range == part->levels[lod].range ? part : nullptr;
}

bool Mesh::matchesGeometryRange() const {
    if (!primitiveId.empty()) return matchedPrimitive() != nullptr;
    const auto& geometry = geometryAsset();
    return geometry && lod == 0 && geometry->primitives.empty() && (!range || range->valid(geometry->indices.size()));
}

void Mesh::publishGeometry(const std::shared_ptr<const MeshAsset>& version) {
    editedGeometry_ = version == source ? nullptr : version;
    const auto& geometry = geometryAsset();
    if (!primitiveId.empty()) selectLod(lod);
    else if (!range) localBounds = geometry->localBounds;
    ++geometryRevision;
}

bool Mesh::selectLod(std::size_t level) {
    const auto& geometry = geometryAsset();
    if (!geometry || !geometry->resource) return false;
    if (primitiveId.empty()) return level == 0 && !range;
    const auto* primitive = geometry->primitive(primitiveId);
    if (!primitive || primitive->materialSlot != materialSlot || level >= primitive->levels.size()) return false;
    const auto& next = primitive->levels[level];
    if (!next.range.valid(geometry->resource->indexCount())) return false;
    lod = level;
    range = next.range;
    localBounds = next.bounds;
    return true;
}

namespace {
// 先检查每个稳定段及其材质绑定，所有分配完成后再更新场景中的引用。
struct MeshBinding {
    std::shared_ptr<const MeshAsset> source;
    std::shared_ptr<MaterialAsset> material;
    std::shared_ptr<MaterialInstance> instance;
    std::optional<MeshRange> range;
    Bounds bounds;

    void publish(Mesh& mesh) const {
        mesh.windBend = source->windBend;
        mesh.castShadows = source->castShadows;
        mesh.source = source;
        mesh.range = range;
        mesh.localBounds = bounds;
        mesh.publishSourceMaterial(material, instance);
    }
};

std::optional<MeshBinding> prepareMesh(const Mesh& mesh, const std::shared_ptr<const MeshAsset>& source,
    const MeshPrimitive* primitive) {
    if (!source->resource || !source->resource->isValid()) return std::nullopt;
    MeshBinding result;
    result.source = source;
    if (mesh.primitiveId.empty()) {
        if (!source->primitives.empty() || mesh.range || mesh.lod) return std::nullopt;
        result.material = source->material;
        result.bounds = source->localBounds;
    } else {
        const auto material = source->materials.find(mesh.materialSlot);
        if (!source->bvh || !primitive || primitive->materialSlot != mesh.materialSlot ||
            material == source->materials.end() || !material->second || mesh.lod >= primitive->levels.size())
            return std::nullopt;
        const auto& level = primitive->levels[mesh.lod];
        if (!level.range.valid(source->resource->indexCount())) return std::nullopt;
        result.material = material->second;
        result.bounds = level.bounds;
        result.range = level.range;
    }
    if (mesh.materialInstance) {
        result.instance = std::make_shared<MaterialInstance>(result.material);
        result.instance->overrides = mesh.materialInstance->overrides;
    }
    return result;
}
}

std::unique_ptr<Mesh> Mesh::fromAsset(const std::shared_ptr<const MeshAsset>& asset, const std::string& primitive) {
    if (!asset) return nullptr;
    auto mesh = std::make_unique<Mesh>();
    mesh->name = asset->name;
    mesh->materialSlot = asset->materialKey;
    const auto* part = primitive.empty() ? nullptr : asset->primitive(primitive);
    if (!primitive.empty()) {
        if (!part) return nullptr;
        mesh->primitiveId = part->id;
        mesh->materialSlot = part->materialSlot;
        mesh->name += " / " + part->id;
    }
    const auto binding = prepareMesh(*mesh, asset, part);
    if (!binding) return nullptr;
    binding->publish(*mesh);
    return mesh;
}

bool Scene::attachModel(const ModelAsset& asset, std::uint64_t sceneId, SceneNode::Id parentId) {
    if (sceneId != instanceId_) return false;
    auto* parent = parentId ? findNode(parentId) : nullptr;
    if (parentId && !parent) return false;
    return attach(instantiateModel(asset), parent);
}

std::size_t Scene::refreshModel(const ModelAsset& asset) {
    std::unordered_map<std::string, std::shared_ptr<MeshAsset>> replacements;
    for (const auto& mesh : asset.meshes) {
        if (!mesh || mesh->meshKey.empty()) continue;
        const auto entry = replacements.emplace(mesh->meshKey, mesh);
        if (!entry.second) entry.first->second.reset();
    }

    struct Change { Mesh* mesh; MeshBinding binding; };
    std::vector<Change> changes;
    for (auto* node : getMeshNodes()) {
        for (const auto& mesh : node->getMeshes()) {
            if (!mesh->source || mesh->source->meshKey.empty()) continue;
            const auto next = replacements.find(mesh->source->meshKey);
            if (next == replacements.end() || !next->second || next->second == mesh->source) continue;
            if (mesh->source->deformation || (mesh->sourceModel && !mesh->sourceModel->animations.empty()) ||
                next->second->deformation || !asset.animations.empty()) {
                // 单个网格无法跨版本更新完整的节点、关节及形变目标绑定。
                Logger::Warn("Retaining mesh until the model pose and geometry can be rebound together. node=" + node->GetName());
                continue;
            }
            if (mesh->hasMaterialBindingOverride()) {
                Logger::Warn("Retaining manually bound material. node=" + node->GetName() +
                    ", slot=" + std::to_string(mesh->slotId()));
                continue;
            }
            if (mesh->geometryAsset() != mesh->source) {
                Logger::Warn("Retaining edited geometry. node=" + node->GetName() +
                    ", slot=" + std::to_string(mesh->slotId()));
                continue;
            }
            if (mesh->primitiveId.empty()) {
                if (mesh->source->materialKey.empty() || mesh->source->materialKey != next->second->materialKey) {
                    Logger::Warn("Retaining mesh with unmatched material. mesh=" + mesh->name);
                    continue;
                }
                // 手工范围没有跨版本身份，即使仍在界内也可能指向另一组面。
                if (mesh->range) {
                    Logger::Warn("Retaining mesh with untracked index range. node=" + node->GetName() +
                        ", slot=" + std::to_string(mesh->slotId()) + ", mesh=" + mesh->name);
                    continue;
                }
            } else {
                if (!mesh->matchesGeometryRange()) {
                    Logger::Warn("Retaining mesh with a custom primitive range. node=" + node->GetName() +
                        ", slot=" + std::to_string(mesh->slotId()) + ", primitive=" + mesh->primitiveId +
                        ", materialSlot=" + mesh->materialSlot);
                    continue;
                }
            }
            const auto* part = mesh->primitiveId.empty() ? nullptr : next->second->primitive(mesh->primitiveId);
            auto binding = prepareMesh(*mesh, next->second, part);
            if (!binding) {
                Logger::Warn("Retaining mesh without matching primitive, material slot or LOD. node=" +
                    node->GetName() + ", slot=" + std::to_string(mesh->slotId()) + ", primitive=" + mesh->primitiveId +
                    ", materialSlot=" + mesh->materialSlot);
                continue;
            }
            changes.push_back({mesh.get(), std::move(*binding)});
        }
    }
    const auto model = asset.weak_from_this().lock();
    for (const auto& change : changes) {
        change.mesh->sourceModel = model;
        change.binding.publish(*change.mesh);
    }
    return changes.size();
}

std::unique_ptr<SceneNode> Scene::instantiateModelNode(const ModelNodeAsset& node, const ModelAsset& asset,
    std::vector<SceneNode*>* playbackNodes) {
    // 实例化只创建场景树和实例状态。不同实例通过 shared_ptr 共享 MeshAsset 的 GPU 资源。
    auto go = std::make_unique<SceneNode>(node.name);
    go->modelInstanceRoot_ = &node == asset.root.get();
    go->getTransform().SetSourceLocalMatrix(node.localTransform);
    if (playbackNodes && node.index < playbackNodes->size()) (*playbackNodes)[node.index] = go.get();

    for (std::size_t attachment = 0; attachment < node.meshIndices.size(); ++attachment) {
        const auto meshIndex = node.meshIndices[attachment];
        if (meshIndex >= asset.meshes.size() || !asset.meshes[meshIndex]) {
            continue;
        }
        const std::shared_ptr<MeshAsset>& meshAsset = asset.meshes[meshIndex];
        const auto add = [&](const std::string& primitive) {
            auto mesh = Mesh::fromAsset(meshAsset, primitive);
            if (!mesh) {
                Logger::Error("Skipping mesh with invalid geometry binding. mesh=" + meshAsset->name);
                return;
            }
            mesh->modelAttachment_ = attachment;
            mesh->sourceModel = asset.weak_from_this().lock();
            go->addMesh(std::move(mesh));
        };
        if (meshAsset->primitives.empty()) add({});
        for (const auto& primitive : meshAsset->primitives) add(primitive.id);
    }

    for (const auto& child : node.children) {
        if (!child) continue;
        go->linkChild(instantiateModelNode(*child, asset, playbackNodes));
    }

    return go;
}

// 通过 AssetManager 获取可共享资源，再实例化为场景 SceneNode 树。
void Scene::createModel(const std::string& modelPath, AssetManager& assets) {
	auto modelAsset = assets.loadModelAsset(modelPath);
	if (!modelAsset) {
		Logger::Error("Scene createModel failed: model asset is null. path=" + modelPath);
		return;
	}

	auto modelGo = instantiateModel(*modelAsset);
	if (!attach(std::move(modelGo))) {
		Logger::Error("Scene createModel failed: could not attach model. path=" + modelPath);
		return;
	}
	Logger::Info("Scene model created. path=" + modelPath);
}


namespace {
SceneNode& attachLight(Scene& scene, const char* name, glm::vec3 position, const SceneLight& light) {
    auto node = std::make_unique<SceneNode>(name);
    node->getTransform().setLocalPosition(position);
    node->setLight(light);
    auto& result = *node;
    if (!scene.attach(std::move(node))) throw std::runtime_error("Could not attach light node.");
    return result;
}
}

SceneNode& Scene::addDirectionalLight(glm::vec3 direction, glm::vec3 color, float intensity) {
    SceneLight light;
    light.type = LightType::Direction;
    light.direction = direction;
    light.color = color;
    light.intensity = intensity;
    light.castShadows = true;
    return attachLight(*this, "Directional Light", glm::vec3(0.f), light);
}

SceneNode& Scene::addPointLight(glm::vec3 position, glm::vec3 color, float intensity) {
    SceneLight light;
    light.type = LightType::Point;
    light.color = color;
    light.intensity = intensity;
    return attachLight(*this, "Point Light", position, light);
}

SceneNode& Scene::addSpotLight(glm::vec3 position, glm::vec3 direction, glm::vec3 color, float intensity) {
    SceneLight light;
    light.type = LightType::Spot;
    light.direction = direction;
    light.color = color;
    light.intensity = intensity;
    light.castShadows = true;
    return attachLight(*this, "Spot Light", position, light);
}

std::size_t Scene::updateWorldTransforms() {
	return updateWorldTransform(*root_, glm::mat4(1.f), false);
}

struct Mesh::PosedBounds {
    std::weak_ptr<const MeshAsset> geometry;
    std::uint64_t geometryRevision;
    MeshRange range;
    std::shared_ptr<const std::vector<std::uint32_t>> vertices;
    glm::mat4 world;
    MeshPose pose;
    Bounds bounds;
};

Bounds Scene::visibleMeshWorldBounds(const SceneNode& node, const Mesh& mesh) const {
    const auto* resource = mesh.gpuResource();
    if (!mesh.visible || !resource ||
        (mesh.range && (!mesh.range->indexCount || !mesh.range->valid(resource->indexCount())))) return {};
    const auto& world = node.getTransform().worldMatrix();
    const auto& geometry = mesh.geometryAsset();
    if (!geometry->deformation) return mesh.localBounds.transformed(world);

    const auto determinant = glm::determinant(glm::dmat4(world));
    if (!std::isfinite(determinant) || determinant == 0.) return {};
    auto pose = meshPoseForMember(node, mesh);
    if (!pose) return {};
    const auto range = mesh.range.value_or(MeshRange{0, static_cast<std::uint32_t>(resource->indexCount())});
    // 局部编辑也能移动关节。以实际调色板和权重比较，覆盖未换动画采样的编辑。
    const auto& cached = mesh.posedBounds_;
    const bool sameGeometry = cached && cached->geometry.lock() == geometry &&
        cached->geometryRevision == mesh.geometryRevision && cached->range == range;
    if (sameGeometry && cached->world == world && cached->pose.joints == pose->joints &&
        cached->pose.morphWeights == pose->morphWeights) return cached->bounds;

    auto vertices = sameGeometry ? cached->vertices :
        std::make_shared<const std::vector<std::uint32_t>>(meshBoundsVertexIndices(*geometry, range));
    const auto bounds = posedMeshBoundsForVertices(*geometry, *pose, *vertices, world);
    mesh.posedBounds_ = std::make_shared<const Mesh::PosedBounds>(Mesh::PosedBounds{
        geometry, mesh.geometryRevision, range, std::move(vertices), world, std::move(*pose), bounds});
    return bounds;
}

Bounds Scene::collectMeshBounds(const SceneNode& node, bool includeChildren) const {
    Bounds result;
    if (!node.isVisibleSelf()) return result;
    const auto include = [&](const Bounds& bounds) {
        if (!bounds.isValid()) return;
        result.encapsulate(bounds.min);
        result.encapsulate(bounds.max);
    };
    for (const auto& mesh : node.getMeshes()) include(visibleMeshWorldBounds(node, *mesh));
    if (includeChildren) {
        for (const auto& child : node.getChildren()) include(collectMeshBounds(*child, true));
    }
    return result;
}

Bounds Scene::visibleNodeMeshBounds(const SceneNode& node) const {
    return isVisibleInHierarchy(&node) ? collectMeshBounds(node, false) : Bounds{};
}

Bounds Scene::visibleWorldBounds(const SceneNode& node, const Mesh* mesh) const {
    if (!isVisibleInHierarchy(&node)) return {};
    if (!mesh) return collectMeshBounds(node, true);
    return node.findMesh(mesh->slotId()) == mesh ? visibleMeshWorldBounds(node, *mesh) : Bounds{};
}

SceneNode* Scene::pickObject(const Camera& camera, float mouseX, float mouseY,
    int viewportWidth, int viewportHeight, Mesh** pickedMesh) {
    if (viewportWidth <= 0 || viewportHeight <= 0) {
        if (pickedMesh) *pickedMesh = nullptr;
        return nullptr;
    }
    const glm::vec2 viewportSize(viewportWidth, viewportHeight);
    return pickObject(camera.getView(viewportSize.x / viewportSize.y),
        glm::vec2(mouseX, mouseY), viewportSize, pickedMesh);
}

SceneNode* Scene::pickObject(const CameraView& view, const glm::vec2& point,
    const glm::vec2& viewportSize, Mesh** pickedMesh) {
    const auto hit = pickViewport(view, point, viewportSize);
    auto* object = hit ? findNode(hit->node) : nullptr;
    if (pickedMesh) *pickedMesh = object ? object->findMesh(hit->slot) : nullptr;
    return object;
}

std::optional<MeshHit> Scene::pickFace(const CameraView& view, const glm::vec2& point, const glm::vec2& viewportSize) {
    return pickInView(view, point, viewportSize, false);
}

std::optional<MeshHit> Scene::pickViewport(const CameraView& view, const glm::vec2& point, const glm::vec2& viewportSize) {
    return pickInView(view, point, viewportSize, true);
}

std::optional<MeshHit> Scene::pickInView(const CameraView& view, const glm::vec2& point, const glm::vec2& viewportSize,
    bool allowDeformedBounds) {
    if (!(point.x >= 0 && point.y >= 0 && point.x < viewportSize.x && point.y < viewportSize.y))
        return std::nullopt;
    glm::vec3 origin, direction;
    if (!view.screenRay(point, viewportSize, origin, direction)) return std::nullopt;
    auto hit = pickRay(origin, direction, allowDeformedBounds);
    if (!hit) return std::nullopt;
    // 屏幕选择止于实际投影的远裁剪面。不能用固定相机距离截断斜向射线。
    const auto clip = glm::dmat4(view.viewProjection()) * glm::dvec4(hit->position, 1);
    if (!(clip.w > 0 && clip.z <= clip.w)) return std::nullopt;
    return hit;
}

std::optional<MeshHit> Scene::pickRay(const glm::dvec3& origin, const glm::dvec3& direction) {
    return pickRay(origin, direction, false);
}

std::optional<MeshHit> Scene::pickRay(const glm::dvec3& origin, const glm::dvec3& direction, bool allowDeformedBounds) {
    if (glm::any(glm::isnan(origin)) || glm::any(glm::isinf(origin)) ||
        glm::any(glm::isnan(direction)) || glm::any(glm::isinf(direction))) return std::nullopt;
    const auto components = glm::abs(direction);
    const double scale = (std::max)({components.x, components.y, components.z});
    if (scale == 0) return std::nullopt;

    std::optional<MeshHit> best;
    for (const auto* node : updateAndCollectVisibleRenderNodes()) {
        if (!node->isPickable() || node->getMeshes().empty()) continue;
        const auto& worldTransform = node->getTransform().worldMatrix();
        const glm::dmat4 world(worldTransform);
        const auto determinant = glm::determinant(world);
        if (!std::isfinite(determinant) || determinant == 0) continue;
        const auto inverse = glm::inverse(world);
        // 平移只作用于原点。保留逆变换后的方向长度，跨对象时统一使用世界命中距离。
        const glm::dvec3 localOrigin(inverse * glm::dvec4(origin, 1));
        const glm::dvec3 localDirection(inverse * glm::dvec4(direction / scale, 0));
        for (const auto& mesh : node->getMeshes()) {
            const auto& asset = mesh->geometryAsset();
            if (!mesh->visible || !asset) continue;
            const bool deformed = bool(asset->deformation);
            MeshHit candidate{node->getId(), mesh->slotId(), 0, glm::dvec3(0.), glm::dvec3(0.), 0., !deformed};
            if (deformed) {
                if (!allowDeformedBounds) continue;
                const auto bounds = visibleMeshWorldBounds(*node, *mesh);
                const auto point = firstBoundsPoint(bounds, origin, direction / scale);
                if (!point) continue;
                candidate.position = *point;
            } else {
                if (!asset->bvh || !intersectsBounds(mesh->localBounds, localOrigin, localDirection)) continue;
                const auto range = mesh->range.value_or(MeshRange{0, static_cast<std::uint32_t>(asset->indices.size())});
                const auto hit = asset->bvh->intersect(*asset, range, localOrigin, localDirection);
                if (!hit) continue;
                candidate.position = glm::dvec3(world * glm::dvec4(hit->position, 1));
                candidate.face = hit->face;
                candidate.barycentric = hit->barycentric;
            }
            const auto offset = candidate.position - origin;
            candidate.distance = std::hypot(offset.x, offset.y, offset.z);
            if (!std::isfinite(candidate.distance)) continue;
            // 同距命中不依赖遍历顺序，重排槽位仍选中同一个面。
            if (best) {
                if (sameHitDistance(candidate.distance, best->distance)) {
                    if (std::tie(candidate.node, candidate.slot, candidate.face) >=
                        std::tie(best->node, best->slot, best->face)) continue;
                } else if (candidate.distance > best->distance) continue;
            }
            best = candidate;
        }
    }
    return best;
}

// 父节点矩阵递归向下传播，Transform 内部再组合运行时 TRS 与导入矩阵。
std::size_t Scene::updateWorldTransform(SceneNode& node, const glm::mat4& parentWorld, bool parentChanged,
	std::vector<SceneNode*>* visible) {
	// 隐藏的子树只停止收集。骨骼可能被其他可见节点引用，仍需传递父级变换。
	if (visible && !node.isVisibleSelf()) visible = nullptr;
	if (visible && hasRenderContent(node, true)) visible->push_back(&node);

	auto& transform = node.transform_;
	const bool changed = parentChanged || transform.dirty_;
	if (changed) {
		transform.world_ = parentWorld * transform.getLocalMatrix();
	}
	std::size_t updated = changed ? 1 : 0;
	for (const auto& child : node.getChildren())
		updated += updateWorldTransform(*child, transform.world_, changed, visible);
	// 收集可见节点可能因分配失败而中断。子树完成前保留父级脏标记，重试时才能更新其余子节点。
	transform.dirty_ = false;
	return updated;
}

NAMESPACE_END
