#include "scene/SceneDestruction.h"
#include "scene/Scene.h"
#include "scene/SceneHierarchy.h"
#include "scene/SceneObjectReferences.h"
#include "scene/SceneSerializer.h"
#include <algorithm>
#include <exception>
#include <map>
#include <set>
#include <stdexcept>
#include <vector>

namespace {

void RemoveObjectReferences(SceneObject &object,
                            const std::map<SceneObjectId, SceneObjectId> &removed) {
	if (object.followCamera && removed.contains(object.followCamera->target))
		object.followCamera.reset();
	if (object.triggerActions)
		std::erase_if(object.triggerActions->actions, [&](const auto &action) {
			return action.UsesTarget() &&
			       (removed.contains(action.target) ||
			        (action.UsesDestination() && removed.contains(action.destination)));
		});
	if (object.prefabLink && removed.contains(object.prefabLink->root))
		object.prefabLink.reset();
	SceneObjectReferences::Remap(object, removed);
}

} // namespace

bool SceneDestruction::Apply(Scene &scene, std::span<const SceneObjectId> roots,
                             std::string &error) {
	try {
		error.clear();
		if (roots.empty())
			return true;
		std::set<SceneObjectId> requested;

		for (auto id : roots) {
			if (!scene.Contains(id))
				throw std::runtime_error(
				    "Destruction requires existing roots.");
			requested.insert(id);
		}

		const std::vector<SceneObjectId> uniqueRoots(requested.begin(), requested.end());
		std::vector<SceneObjectId> objectsToDelete;
		if (!SceneHierarchy::ExpandSelection(scene, uniqueRoots, objectsToDelete))
			throw std::runtime_error("Destruction hierarchy is invalid.");
		std::map<SceneObjectId, SceneObjectId> removed;
		for (const auto id : objectsToDelete)
			removed.emplace(id, 0);
		auto objects = scene.GetObjects();
		for (const auto id : objectsToDelete)
			objects.erase(id);

		for (auto &[id, object] : objects) {
			RemoveObjectReferences(object, removed);
		}

		if (!SceneSerializer::ReplaceObjectsIfSerializable(scene, std::move(objects)))
			throw std::runtime_error("Destruction produced invalid scene data.");
		return true;
	} catch (const std::exception &exception) {
		error = exception.what();
		return false;
	}
}
