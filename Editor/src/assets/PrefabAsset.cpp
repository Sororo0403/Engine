#include "assets/PrefabAsset.h"

#include "platform/windows/FileUtils.h"
#include "platform/windows/PathUtils.h"
#include "scene/PrefabSerializer.h"
#include "scene/Scene.h"
#include "selection/EditorClipboard.h"
#include <array>
#include <map>
#include <stdexcept>
#include <utility>

namespace {
/// <summary>
/// Engineと共通の階層検証を行い、編集操作で扱う例外へ変換する
/// </summary>
/// <param name="scene">変更しないPrefab</param>
/// <returns>単独の根のID。無効なら失敗理由を例外にする</returns>
SceneObjectId Validate(const Scene &scene) {
	SceneObjectId root = 0;
	std::string error;
	if (!PrefabSerializer::Validate(scene, root, error))
		throw std::runtime_error(error);
	return root;
}
} // namespace

bool PrefabAsset::Capture(const Scene &source, SceneObjectId root,
                          Scene &result, std::string &error) {
	try {
		EditorClipboard copy;

		if (!copy.Copy(source, std::array{root})) {
			throw std::runtime_error(
			    "Select one valid root. Its world transform must be "
			    "representable without shear when detached from its parent.");
		}

		std::map<SceneObjectId, SceneObject> objects;

		for (std::size_t i = 0; i < copy.GetSourceIds().size(); ++i) {
			auto object = copy.GetObjects()[i];
			object.prefabLink.reset();
			objects.emplace(copy.GetSourceIds()[i], std::move(object));
		}

		Scene candidate;
		candidate.ReplaceObjects(std::move(objects));
		Validate(candidate);
		const auto origin = candidate.FindObject(root)->transform.translation;
		candidate.FindObject(root)->transform.translation = {};

		for (const auto &[id, value] : candidate.GetObjects()) {
			(void)value;

			if (auto &respawn = candidate.FindObject(id)->respawn; respawn) {
				respawn->threshold -= respawn->Coordinate(origin);
				respawn->position = {respawn->position.x - origin.x,
				                     respawn->position.y - origin.y,
				                     respawn->position.z - origin.z};
			}
		}

		Validate(candidate);
		result.AdoptValidatedObjects(candidate);
		error.clear();
		return true;
	} catch (const std::exception &exception) {
		error = exception.what();
		return false;
	}
}

bool PrefabAsset::Save(const Scene &source, SceneObjectId root,
                       const std::filesystem::path &path, std::string &error) {
	try {
		if (!PrefabSerializer::IsPrefabPath(path) ||
		    !PathUtils::IsValidFileName(path.filename())) {
			throw std::invalid_argument(
			    "Choose a valid .prefab.json file name.");
		}

		const auto destination = PathUtils::ResolveFromExecutable(path);
		std::string text;

		if (!PrefabSerializer::Serialize(source, root, destination, text, error)) {
			return false;
		}

		return FileUtils::WriteTextAtomically(destination, text, error, false);
	} catch (const std::exception &exception) {
		error = exception.what();
		return false;
	}
}
