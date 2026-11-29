#include "scene/SceneObjects.h"

#include "history/EditorHistory.h"
#include "scene/Scene.h"
#include "scene/SceneSerializer.h"
#include "selection/EditorClipboard.h"
#include <map>
#include <ranges>
#include <utility>

std::vector<SceneObjectId> SceneObjects::Append(const Scene &source,
                                                EditorHistory &history) {
	std::vector<SceneObjectId> originalOrder;
	originalOrder.reserve(source.GetObjects().size());
	for (const auto id : source.GetObjects() | std::views::keys) {
		originalOrder.push_back(id);
	}

	EditorClipboard copied;
	if (!copied.Copy(source, originalOrder)) {
		return {};
	}
	copied.DetachExternalReferences();

	std::map<SceneObjectId, SceneObject> byId;
	const auto copiedObjects = copied.GetObjects();
	const auto copiedIds = copied.GetSourceIds();
	for (std::size_t i = 0; i < copiedIds.size(); ++i) {
		byId.emplace(copiedIds[i], copiedObjects[i]);
	}

	Scene candidate;
	candidate.ReplaceObjects(std::move(byId));
	if (!SceneSerializer::Validate(candidate)) {
		return {};
	}

	std::vector<SceneObject> objects;
	// コピー時の階層順から、呼び出し元に返す元のID順へ戻す。
	objects.reserve(originalOrder.size());
	for (const auto id : originalOrder) {
		objects.push_back(std::move(*candidate.FindObject(id)));
	}

	return history.CreateObjects(std::move(objects), originalOrder);
}
