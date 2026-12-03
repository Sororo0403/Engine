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

bool ScenePatchCommand::ValidateResult(const Scene &scene) const {
	std::vector<SceneObjectId> changed;
	changed.reserve(changes_.size());
	for (const auto &change : changes_)
		changed.push_back(change.id);
	return SceneSerializer::ValidateChangedObjects(scene, changed);
}

bool ScenePatchCommand::Undo(Scene &scene) const {
	return Apply(scene, &Change::after, &Change::before);
}

bool ScenePatchCommand::Redo(Scene &scene) const {
	return Apply(scene, &Change::before, &Change::after);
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

bool ScenePatchCommand::Apply(Scene &scene, ObjectState expectedState,
                              ObjectState nextState) const {
	// 変更対象が記録時の状態と一致することを、差分の適用前に確認する。
	for (const auto &change : changes_) {
		const auto &expected = change.*expectedState;
		const auto *current = scene.FindObject(change.id);

		const bool matches = expected ? current && *current == *expected
		                              : current == nullptr;
		if (!matches) {
			return false;
		}
	}

	auto objects = scene.GetObjects();
	for (const auto &change : changes_) {
		const auto &value = change.*nextState;
		objects.erase(change.id);
		if (value)
			objects.try_emplace(change.id, *value);
	}

	Scene candidate;
	candidate.ReplaceObjects(std::move(objects));
	if (!candidate.SetLighting(scene.GetLighting()) ||
	    !ValidateResult(candidate))
		return false;
	scene.AdoptValidatedObjects(candidate);
	return true;
}
