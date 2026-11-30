#include "scene/SceneActivity.h"

#include "scene/Scene.h"
#include <span>
#include <vector>

namespace {
void BuildStatesInEvaluationOrder(
    const Scene &scene, std::span<const SceneObjectId> order,
    SceneActivity::States &states) {
	SceneActivity::States result;

	for (const auto id : order) {
		const auto &object = *scene.FindObject(id);
		const auto parent = object.GetParentId();
		result.emplace(id, object.active && (parent == 0 || result.at(parent)));
	}

	states.swap(result);
}
} // namespace

bool SceneActivity::BuildStates(const Scene &scene, States &states) {
	std::vector<SceneObjectId> order;

	if (!SceneHierarchy::GetEvaluationOrder(scene, order)) {
		return false;
	}

	BuildStatesInEvaluationOrder(scene, order, states);
	return true;
}

bool SceneActivity::BuildStatesAndWorldTransforms(
    const Scene &scene, States &states, SceneHierarchy::WorldTransforms &transforms,
    SceneHierarchy::EvaluationError *error) {
	std::vector<SceneObjectId> order;
	if (!SceneHierarchy::BuildWorldTransforms(scene, transforms, &order, error)) {
		return false;
	}

	BuildStatesInEvaluationOrder(scene, order, states);
	return true;
}

bool SceneActivity::IsActive(const Scene &scene, SceneObjectId id) {
	if (id == 0) {
		return false;
	}

	std::size_t visited = 0;

	while (id != 0) {
		const auto *object = scene.FindObject(id);

		if (!object || !object->active || ++visited > scene.GetObjects().size()) {
			return false;
		}

		id = object->GetParentId();
	}

	return true;
}
