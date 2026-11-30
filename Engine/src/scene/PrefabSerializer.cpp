#include "scene/PrefabSerializer.h"
#include "scene/EmbeddedSceneDocument.h"
#include "platform/windows/PathUtils.h"
#include "platform/windows/FileUtils.h"
#include "scene/Scene.h"
#include "scene/SceneAssetReferences.h"
#include "scene/SceneObjectReferences.h"
#include "scene/SceneSerializer.h"
#include <format>
#include <stdexcept>
#include <utility>

namespace {
using Json = nlohmann::json;
constexpr auto kPrefabFormat = "EnginePrefab";
constexpr int kPrefabVersion = 2;

struct PrefabHierarchy {
	SceneObjectId root;
	SceneObjectId minimumNextSourceId;
};

/// <summary>
/// 単一ルート、参照範囲、シーン形式での書き出し可否を検証する
/// </summary>
/// <param name="scene">検証するPrefab</param>
/// <returns>根のIDと、既存IDと重ならない次のIDの最小値。無効な階層や参照は例外</returns>
PrefabHierarchy ValidatePrefabContents(const Scene &scene) {
	SceneObjectId root = 0;
	const auto &objects = scene.GetObjects();
	std::vector<SceneObjectId> ids;
	ids.reserve(objects.size());

	for (const auto &[id, object] : objects) {
		if (object.prefabLink) {
			throw std::runtime_error(
			    "Prefab assets must contain unpacked object data.");
		}

		ids.push_back(id);

		if (!object.GetParentId()) {
			if (root) {
				throw std::runtime_error(
				    "A Prefab must have exactly one root object.");
			}

			root = id;
		}
	}

	if (!root) {
		throw std::runtime_error(
		    "The Prefab hierarchy is empty or disconnected.");
	}

	for (const auto &[id, object] : objects) {
		if (SceneObjectReferences::HasExternal(object, ids)) {
			throw std::runtime_error(
			    std::format("Object '{}' (ID {}) references an object outside "
			                "the Prefab. Include that object under the "
			                "selected root or clear the reference.",
			                object.name, id));
		}
	}
	// 共通のシーン検証が循環・不在の親を拒否するため、根が一つなら全物体がその下にある。
	if (!SceneSerializer::Validate(scene)) {
		throw std::runtime_error(
		    "The Prefab contains invalid object settings.");
	}

	return {root, ids.back() + 1};
}

void ResolvePrefabAssetPaths(Scene &scene, const std::filesystem::path &directory) {
	SceneAssetReferences::Rewrite(scene, [&](const auto &path) {
		return (directory / path).lexically_normal();
	});
}

void MakePrefabAssetPathsRelative(Scene &scene, const std::filesystem::path &directory) {
	SceneAssetReferences::Rewrite(scene, [&](const auto &path) {
		const auto absolute = PathUtils::ResolveFromExecutable(path);
		const auto relative = absolute.lexically_relative(directory);
		return relative.empty() ? absolute : relative;
	});
}

bool ReadPrefab(const std::filesystem::path &path, Scene &result,
                std::string &error, SceneObjectId *nextSourceId,
                auto readDocument) {
	try {
		if (!PrefabSerializer::IsPrefabPath(path))
			throw std::invalid_argument("Choose a .prefab.json asset.");
		const auto source = PathUtils::ResolveFromExecutable(path);
		const auto document = readDocument(source);
		if (document.at("format") != kPrefabFormat ||
		    !document.at("version").is_number_integer() ||
		    document.at("version") != kPrefabVersion ||
		    !document.at("root").is_number_unsigned()) {
			throw std::runtime_error("Unsupported Prefab format.");
		}
		Scene candidate;
		if (!EmbeddedSceneDocument::Read(candidate, document.at("scene"))) {
			throw std::runtime_error("The Prefab object settings are invalid.");
		}
		ResolvePrefabAssetPaths(candidate, source.parent_path());
		const auto [root, minimumNextSourceId] = ValidatePrefabContents(candidate);
		if (root != document.at("root").get<SceneObjectId>()) {
			throw std::runtime_error("The Prefab root does not match its hierarchy.");
		}
		const auto &nextId = document.at("nextSourceId");
		if (!nextId.is_number_unsigned() || nextId < minimumNextSourceId) {
			throw std::runtime_error("Prefab source ID counter is invalid.");
		}
		const auto counter = nextId.get<SceneObjectId>();

		result.AdoptValidatedObjects(candidate);

		if (nextSourceId) {
			*nextSourceId = counter;
		}

		error.clear();
		return true;
	} catch (const std::exception &exception) {
		error = exception.what();
		return false;
	}
}

} // namespace

bool PrefabSerializer::IsPrefabPath(const std::filesystem::path &path) {
	return PathUtils::HasTypedJsonExtension(path, ".prefab");
}

bool PrefabSerializer::Load(const std::filesystem::path &path, Scene &result,
                            std::string &error, SceneObjectId *nextSourceId) {
	return ReadPrefab(path, result, error, nextSourceId, [](const auto &source) {
		auto input = FileUtils::OpenBinaryInput(source, "Could not open the Prefab asset.");
		return Json::parse(input);
	});
}

bool PrefabSerializer::Deserialize(std::string_view text,
                                   const std::filesystem::path &path,
                                   Scene &result, std::string &error,
                                   SceneObjectId *nextSourceId) {
	return ReadPrefab(path, result, error, nextSourceId,
	                  [text](const auto &) { return Json::parse(text); });
}

bool PrefabSerializer::Serialize(const Scene &source,
                                 std::optional<SceneObjectId> expectedRoot,
                                 const std::filesystem::path &path,
                                 std::string &text, std::string &error,
                                 SceneObjectId nextSourceId) {
	try {
		if (!IsPrefabPath(path)) {
			throw std::runtime_error("Prefab root or destination is invalid.");
		}
		const auto [root, minimumNextSourceId] = ValidatePrefabContents(source);
		if (expectedRoot && root != *expectedRoot) {
			throw std::runtime_error("Prefab root or destination is invalid.");
		}

		const auto counter = nextSourceId == 0 ? minimumNextSourceId : nextSourceId;
		if (counter < minimumNextSourceId) {
			throw std::runtime_error(
			    "Prefab source ID counter must be greater than existing IDs.");
		}

		Scene candidate;
		candidate.ReplaceObjects(source.GetObjects());
		MakePrefabAssetPathsRelative(
		    candidate, PathUtils::ResolveFromExecutable(path).parent_path());
		Json data;
		if (!EmbeddedSceneDocument::Write(candidate, data)) {
			throw std::runtime_error("Could not encode the Prefab references.");
		}

		const Json document{{"format", kPrefabFormat},
		                    {"version", kPrefabVersion},
		                    {"root", root},
		                    {"nextSourceId", counter},
		                    {"scene", std::move(data)}};
		auto result = document.dump(2);
		text.swap(result);
		error.clear();
		return true;
	} catch (const std::exception &exception) {
		error = exception.what();
		return false;
	}
}

bool PrefabSerializer::Validate(const Scene &scene, SceneObjectId &root,
                                std::string &error) {
	try {
		root = ValidatePrefabContents(scene).root;
		error.clear();
		return true;
	} catch (const std::exception &exception) {
		error = exception.what();
		return false;
	}
}
