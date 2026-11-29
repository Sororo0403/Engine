#include "scene/PrefabSerializer.h"
#include "scene/EmbeddedSceneDocument.h"
#include "platform/windows/PathUtils.h"
#include "platform/windows/FileUtils.h"
#include "scene/Scene.h"
#include "scene/SceneAssetReferences.h"
#include "scene/SceneHierarchy.h"
#include "scene/SceneObjectReferences.h"
#include "scene/SceneSerializer.h"
#include <format>
#include <stdexcept>
#include <utility>

namespace {
using Json = nlohmann::json;
constexpr int kPrefabVersion = 2;

struct PrefabHierarchy {
	SceneObjectId root;
	SceneObjectId minimumNextSourceId;
};

/// <summary>
/// 全物体が1つの階層を構成し、範囲外を参照しないことを確認する
/// </summary>
/// <param name="scene">検証するPrefab</param>
/// <returns>根のIDと、既存IDと重ならない次のIDの最小値。無効な階層や参照は例外</returns>
PrefabHierarchy ValidateHierarchy(const Scene &scene) {
	SceneObjectId root = 0;
	std::vector<SceneObjectId> ids;

	for (const auto &[id, object] : scene.GetObjects()) {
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

	std::vector<SceneObjectId> subtree;

	if (!root || !SceneHierarchy::GetSubtree(scene, root, subtree) ||
	    subtree.size() != ids.size()) {
		throw std::runtime_error(
		    "The Prefab hierarchy is empty or disconnected.");
	}

	for (const auto &[id, object] : scene.GetObjects()) {
		if (SceneObjectReferences::HasExternal(object, ids)) {
			throw std::runtime_error(
			    std::format("Object '{}' (ID {}) references an object outside "
			                "the Prefab. Include that object under the "
			                "selected root or clear the reference.",
			                object.name, id));
		}
	}


	if (!SceneSerializer::Validate(scene)) {
		throw std::runtime_error(
		    "The Prefab contains invalid object settings.");
	}

	return {root, ids.back() + 1};
}

/// <summary>
/// 素材の直接参照だけを、保存先基準または読み込み後の絶対パスへ変換する
/// </summary>
/// <param name="scene">階層を変更せず参照を更新するシーン</param>
/// <param name="base">Prefabファイルの絶対フォルダ</param>
/// <param name="saving">true:実行ファイル基準から保存先基準へ変換 false:保存先基準を絶対パスへ変換</param>
void RewriteReferences(Scene &scene, const std::filesystem::path &base,
                       bool saving) {
	SceneAssetReferences::Rewrite(scene, [&](const auto &path) {
		if (!saving) {
			return (base / path).lexically_normal();
		}
		const auto absolute = PathUtils::ResolveFromExecutable(path);
		const auto relative = absolute.lexically_relative(base);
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
		if (document.at("format") != "EnginePrefab" ||
		    !document.at("version").is_number_integer() ||
		    document.at("version") != kPrefabVersion ||
		    !document.at("root").is_number_unsigned()) {
			throw std::runtime_error("Unsupported Prefab format.");
		}
		Scene candidate;
		if (!EmbeddedSceneDocument::Read(candidate, document.at("scene"))) {
			throw std::runtime_error("The Prefab object settings are invalid.");
		}
		RewriteReferences(candidate, source.parent_path(), false);
		const auto hierarchy = ValidateHierarchy(candidate);
		if (hierarchy.root != document.at("root").get<SceneObjectId>()) {
			throw std::runtime_error("The Prefab root does not match its hierarchy.");
		}
		if (!document.at("nextSourceId").is_number_unsigned() ||
		    document.at("nextSourceId") < hierarchy.minimumNextSourceId) {
			throw std::runtime_error("Prefab source ID counter is invalid.");
		}
		const auto counter = document.at("nextSourceId").get<SceneObjectId>();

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
		const auto [root, minimum] = ValidateHierarchy(source);
		if (expectedRoot && root != *expectedRoot) {
			throw std::runtime_error("Prefab root or destination is invalid.");
		}

		if (!nextSourceId) {
			nextSourceId = minimum;
		}

		if (nextSourceId < minimum) {
			throw std::runtime_error(
			    "Prefab source ID counter must be greater than existing IDs.");
		}

		Scene candidate;
		candidate.ReplaceObjects(source.GetObjects());
		RewriteReferences(candidate,
		                  PathUtils::ResolveFromExecutable(path).parent_path(),
		                  true);
		Json data;
		if (!EmbeddedSceneDocument::Write(candidate, data)) {
			throw std::runtime_error("Could not encode the Prefab references.");
		}

		const Json document{{"format", "EnginePrefab"},
		                    {"version", kPrefabVersion},
		                    {"root", root},
		                    {"nextSourceId", nextSourceId},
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
		root = ValidateHierarchy(scene).root;
		error.clear();
		return true;
	} catch (const std::exception &exception) {
		error = exception.what();
		return false;
	}
}
