#include "history/ScenePatchCommand.h"

#include "scene/Scene.h"
#include "scene/SceneSerializer.h"
#include <utility>

ScenePatchCommand::ScenePatchCommand(const Scene &before, const Scene &after) {
	const auto &previous = before.GetObjects();
	const auto &current = after.GetObjects();
	auto old = previous.begin();
	auto next = current.begin();

	// 両方の一覧をID順に進め、片方だけにある物体は削除・追加として記録する。
	while (old != previous.end() || next != current.end()) {
		if (next == current.end() ||
		    (old != previous.end() && old->first < next->first)) {
			changes_.emplace_back(old->first, old->second, std::nullopt);
			++old;
		} else if (old == previous.end() || next->first < old->first) {
			changes_.emplace_back(next->first, std::nullopt, next->second);
			++next;
		} else {
			if (!(old->second == next->second))
				changes_.emplace_back(old->first, old->second, next->second);
			++old;
			++next;
		}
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

	auto objects = scene.GetObjects();
	for (const auto &[id, before, after] : changes_) {
		const auto &value = undo ? before : after;
		objects.erase(id);
		if (value)
			objects.try_emplace(id, *value);
	}

	Scene candidate;
	candidate.ReplaceObjects(std::move(objects));
	if (!candidate.SetLighting(scene.GetLighting()) ||
	    !candidate.SetFog(scene.GetFog()) ||
	    !SceneSerializer::Validate(candidate))
		return false;

	// シーン全体を検証した後、この履歴が扱う物体だけを反映する。
	scene.AdoptValidatedObjects(candidate);
	return true;
}
