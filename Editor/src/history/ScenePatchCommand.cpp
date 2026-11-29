#include "history/ScenePatchCommand.h"

#include "scene/Scene.h"
#include "scene/SceneSerializer.h"
#include <set>
#include <utility>

ScenePatchCommand::ScenePatchCommand(const Scene &before, const Scene &after) {
	std::set<SceneObjectId> ids;

	for (const auto &[id, object] : before.GetObjects()) {
		(void)object;
		ids.insert(id);
	}

	for (const auto &[id, object] : after.GetObjects()) {
		(void)object;
		ids.insert(id);
	}

	for (const auto id : ids) {
		const auto *old = before.FindObject(id), *next = after.FindObject(id);

		if (old && next && *old == *next) {
			continue;
		}

		changes_.emplace_back(id, old ? std::optional{*old} : std::nullopt,
		                      next ? std::optional{*next} : std::nullopt);
	}
}

bool ScenePatchCommand::HasChanges() const {
	return !changes_.empty();
}

bool ScenePatchCommand::Undo(Scene &scene) const {
	return Apply(scene, true);
}

bool ScenePatchCommand::Redo(Scene &scene) const {
	return Apply(scene, false);
}

void ScenePatchCommand::RewriteObjects(
    const SceneAssetReferences::ObjectRewrite &rewrite) {
	for (auto member : {&Change::before, &Change::after}) {
		for (auto &change : changes_) {
			if (auto &object = change.*member)
				rewrite(*object);
		}
	}
}

bool ScenePatchCommand::Apply(Scene &scene, bool undo) const {
	for (const auto &[id, before, after] : changes_) {
		const auto &expected = undo ? after : before;
		const auto *current = scene.FindObject(id);

		if ((bool(current) != bool(expected)) ||
		    (current && !(*current == *expected))) {
			return false;
		}
	}

	return scene.ApplyTransaction([&](Scene &candidate) {
		auto objects = candidate.GetObjects();

		for (const auto &[id, before, after] : changes_) {
			const auto &value = undo ? before : after;
			objects.erase(id);
			if (value)
				objects.try_emplace(id, *value);
		}

		candidate.ReplaceObjects(std::move(objects));
		std::string text;
		return SceneSerializer::Serialize(candidate, text);
	});
}
