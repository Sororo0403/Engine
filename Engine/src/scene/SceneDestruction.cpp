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
		if (!scene.ApplyTransaction([&](Scene &working) {
			    auto objects = working.GetObjects();
			    for (const auto id : objectsToDelete)
				    objects.erase(id);

			    for (auto &[id, o] : objects) {
				    if (o.followCamera &&
				        removed.contains(o.followCamera->target))
					    o.followCamera.reset();
				    if (o.triggerActions)
					    std::erase_if(
					        o.triggerActions->actions, [&](const auto &action) {
						        const bool targetRemoved =
						            removed.contains(action.target);
						        const bool destinationRemoved =
						            action.UsesDestination() &&
						            removed.contains(action.destination);
						        return action.UsesTarget() &&
						               (targetRemoved || destinationRemoved);
					        });
				    if (o.prefabLink && removed.contains(o.prefabLink->root))
					    o.prefabLink.reset();
				    SceneObjectReferences::Remap(o, removed);
			    }

			    working.ReplaceObjects(std::move(objects));
			    if (!SceneSerializer::Validate(working))
				    throw std::runtime_error(
				        "Destruction produced invalid scene data.");
			    return true;
		    }))
			throw std::runtime_error("Could not apply object destruction.");
		return true;
	} catch (const std::exception &exception) {
		error = exception.what();
		return false;
	}
}
