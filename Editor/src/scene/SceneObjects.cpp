#include "scene/SceneObjects.h"

#include "history/EditorHistory.h"
#include "scene/Scene.h"
#include "scene/SceneSerializer.h"
#include "selection/EditorClipboard.h"
#include <map>
#include <string>
#include <utility>

std::vector<SceneObjectId> SceneObjects::Append(const Scene &source,
                                                EditorHistory &history) {
	std::vector<SceneObjectId> ids;
	ids.reserve(source.GetObjects().size());
	for (const auto &[id, object] : source.GetObjects()) {
		ids.push_back(id);
	}

	EditorClipboard copied;
	if (!copied.Copy(source, ids)) {
		return {};
	}
	copied.DetachExternalReferences();

	std::map<SceneObjectId, SceneObject> byId;
	const auto values = copied.GetObjects();
	const auto sourceIds = copied.GetSourceIds();
	for (std::size_t i = 0; i < sourceIds.size(); ++i) {
		byId.emplace(sourceIds[i], values[i]);
	}

	Scene candidate;
	candidate.ReplaceObjects(std::move(byId));
	std::string text;
	if (!SceneSerializer::Serialize(candidate, text)) {
		return {};
	}

	std::vector<SceneObject> objects;
	objects.reserve(ids.size());
	for (const auto id : ids) {
		objects.push_back(std::move(*candidate.FindObject(id)));
	}

	return history.CreateObjects(std::move(objects), ids);
}
