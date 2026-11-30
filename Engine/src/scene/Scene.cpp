#include "scene/Scene.h"
#include "scene/SceneHierarchy.h"

#include "math/TransformUtils.h"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

SceneObjectId Scene::CreateObject(std::string name,
                                  std::filesystem::path modelPath) {
	SceneObject object;
	object.name = std::move(name);

	if (!modelPath.empty()) {
		object.mesh = MeshComponent{std::move(modelPath)};
		object.meshRenderer = MeshRendererComponent{};
	}

	return CreateObject(std::move(object));
}

SceneObjectId Scene::CreateObject(SceneObject object) {
	if (nextObjectId_ == (std::numeric_limits<SceneObjectId>::max)()) {
		throw std::overflow_error("Scene: 物体番号の上限に達しました。");
	}

	if (!TransformUtils::IsValid(object.transform)) {
		throw std::invalid_argument(
		    "Scene::CreateObject: 変形情報が無効です。");
	}

	if (const auto parentId = object.GetParentId();
	    parentId != 0 && !Contains(parentId)) {
		throw std::invalid_argument(
		    "Scene::CreateObject: 親の物体が存在しません。");
	}

	if (object.name.empty()) {
		object.name = "Object";
	}

	const SceneObjectId id = nextObjectId_;

	// 全データの格納に成功してから次の番号へ進める
	if (!objects_.try_emplace(id, std::move(object)).second) {
		throw std::logic_error(
		    "Scene::CreateObject: 物体のIDが重複しています。");
	}

	++nextObjectId_;
	return id;
}

bool Scene::DestroyObject(SceneObjectId id) {
	const auto object = objects_.find(id);
	if (object == objects_.end() || id == 0) {
		return false;
	}

	// 子が一つでも残っていれば削除できない。
	const auto hasChild = std::ranges::any_of(objects_, [id](const auto &entry) {
		return entry.second.GetParentId() == id;
	});
	if (hasChild) {
		return false;
	}

	objects_.erase(object);
	return true;
}

bool Scene::Contains(SceneObjectId id) const {
	return objects_.contains(id);
}

SceneObject *Scene::FindObject(SceneObjectId id) {
	const auto found = objects_.find(id);

	if (found == objects_.end()) {
		return nullptr;
	}

	return &found->second;
}

const SceneObject *Scene::FindObject(SceneObjectId id) const {
	const auto found = objects_.find(id);

	if (found == objects_.end()) {
		return nullptr;
	}

	return &found->second;
}

const std::map<SceneObjectId, SceneObject> &Scene::GetObjects() const {
	return objects_;
}

std::map<SceneObjectId, SceneObject> Scene::TakeObjects() && {
	return std::exchange(objects_, {});
}

void Scene::Clear() {
	objects_.clear();
	lighting_.reset();
	fog_ = {};
}

void Scene::ReplaceObjects(std::map<SceneObjectId, SceneObject> objects) {
	Scene candidate;

	if (!objects.empty()) {
		const auto largestId = objects.rbegin()->first;
		if (objects.begin()->first == 0) {
			throw std::invalid_argument(
			    "Scene::ReplaceObjects: 物体のIDには0を使用できません。");
		}
		if (largestId == (std::numeric_limits<SceneObjectId>::max)()) {
			throw std::invalid_argument(
			    "Scene::ReplaceObjects: 最大値の物体IDでは次のIDを発行できません。");
		}

		candidate.nextObjectId_ = largestId + 1;
	}

	candidate.objects_ = std::move(objects);
	std::vector<SceneObjectId> order;
	SceneHierarchy::EvaluationError error;

	if (!SceneHierarchy::GetEvaluationOrder(candidate, order, &error)) {
		throw std::invalid_argument("Scene::ReplaceObjects: " + error.message);
	}

	// 物体の置き換えと既存の発行済みIDの引き継ぎを、まとめて確定する。
	AdoptValidatedObjects(candidate);
}

bool Scene::RestoreObject(SceneObjectId id, const SceneObject &object) {
	const auto parentId = object.GetParentId();
	// 履歴から復元できるのは発行済みのIDで、親が先に復元されている物体。
	if (id == 0 || id >= nextObjectId_ || (parentId != 0 && !Contains(parentId))) {
		return false;
	}

	return objects_.try_emplace(id, object).second;
}

bool Scene::ApplyTransaction(const std::function<bool(Scene &)> &operation) {
	if (!operation) {
		return false;
	}

	// 現在の状態を複製し、検証は操作が終わった候補に対して行う。
	Scene candidate;
	candidate.objects_ = objects_;
	candidate.CopySettingsAndIssuedIdsFrom(*this);

	if (!operation(candidate)) {
		return false;
	}

	std::vector<SceneObjectId> order;
	if (!SceneHierarchy::GetEvaluationOrder(candidate, order)) {
		return false;
	}

	// 全操作が成功してから、保持するデータを置き換える
	AdoptValidated(candidate);

	return true;
}

void Scene::CopyFrom(const Scene &source) {
	Scene candidate;
	candidate.ReplaceObjects(source.objects_);
	candidate.CopySettingsAndIssuedIdsFrom(source);
	AdoptValidated(candidate);
}

void Scene::CopySettingsAndIssuedIdsFrom(const Scene &source) {
	lighting_ = source.lighting_;
	fog_ = source.fog_;
	// 削除済み物体のIDも復元できるよう、発行済み番号を引き継ぐ。
	IncludeIssuedIdsFrom(source);
}

bool Scene::SetLighting(std::optional<LightingSettings> lighting) {
	if (lighting && !lighting->IsValid()) {
		return false;
	}

	lighting_ = lighting;
	return true;
}

bool Scene::SetFog(const FogSettings &fog) {
	if (!fog.IsValid()) {
		return false;
	}

	fog_ = fog;
	return true;
}

void Scene::Swap(Scene &other) noexcept {
	objects_.swap(other.objects_);
	lighting_.swap(other.lighting_);
	std::swap(fog_, other.fog_);
	std::swap(nextObjectId_, other.nextObjectId_);
}

void Scene::AdoptValidated(Scene &candidate) noexcept {
	Swap(candidate);
	IncludeIssuedIdsFrom(candidate);
}

void Scene::AdoptValidatedObjects(Scene &candidate) noexcept {
	objects_.swap(candidate.objects_);
	IncludeIssuedIdsFrom(candidate);
}

void Scene::IncludeIssuedIdsFrom(const Scene &source) noexcept {
	nextObjectId_ = (std::max)(nextObjectId_, source.nextObjectId_);
}
