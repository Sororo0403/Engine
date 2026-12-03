#include "assets/SceneImporter.h"
#include "assets/SceneDependencyGraph.h"

#include "assets/AssetDependencies.h"
#include "assets/AssetFolders.h"
#include "assets/ImageValidation.h"
#include "audio/WaveReader.h"
#include "files/OutputDirectory.h"
#include "gameplay/GameConfig.h"
#include "platform/windows/PathUtils.h"
#include "scene/EmbeddedSceneDocument.h"
#include "scene/PrefabSerializer.h"
#include "scene/Scene.h"
#include "scene/SceneAssetReferences.h"
#include "scene/SceneSerializer.h"
#include "scripting/LuaScript.h"
#include <Windows.h>
#include <algorithm>
#include <format>
#include <fstream>
#include <json.hpp>
#include <map>
#include <new>
#include <set>
#include <stdexcept>
#include <utility>

namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;

/// <summary>
/// Windows上の同じパスを、大文字・小文字を区別せず照合する
/// </summary>
struct PathLess {
	bool operator()(const fs::path &a, const fs::path &b) const {
		return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) ==
		       CSTR_LESS_THAN;
	}
};

/// <summary>
/// パッケージ内の通常ファイルを確認し、リンクと不正なローカル名を拒否する
/// </summary>
/// <param name="root">正規化済みのパッケージルート</param>
/// <param name="input">絶対パス、またはパッケージ基準の相対パス</param>
/// <returns>ルート内の正規化した絶対パス。無効なら例外</returns>
fs::path PackageFile(const fs::path &root, const fs::path &input) {
	if (input.empty() || input.native().find(L'\0') != std::wstring::npos ||
	    (input.has_root_path() && !input.is_absolute())) {
		throw std::invalid_argument("A scene asset has an invalid path.");
	}

	const auto normal =
	    (input.is_absolute() ? input : root / input).lexically_normal();
	const auto relative = PathUtils::RelativeInside(root, normal);

	if (relative.empty()) {
		throw std::runtime_error(
		    "A scene asset must be a file inside the game package.");
	}

	if (std::any_of(relative.begin(), relative.end(), [](const auto &part) {
		    return !PathUtils::IsValidFileName(part);
		    })) {
		throw std::runtime_error("A scene asset has an invalid local file name.");
	}

	for (auto part = normal; part.has_filename(); part = part.parent_path()) {
		const auto attributes = GetFileAttributesW(part.c_str());

		if (attributes != INVALID_FILE_ATTRIBUTES &&
		    (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
			throw std::runtime_error("Copy linked scene assets into the game "
			                         "package before importing.");
		}
	}

	const auto file = fs::canonical(normal);
	PathUtils::RelativeInside(root, file);

	if (!fs::is_regular_file(file)) {
		throw std::runtime_error("A scene asset is not a regular file.");
	}

	return file;
}

/// <summary>
/// 明示割り当て画像を復号検証し、失敗時は参照先を含む理由を報告する
/// </summary>
/// <param name="path">パッケージ内で確認済みの通常ファイル</param>
/// <param name="maximumDimension">画像の各辺の上限。UIは4096、それ以外は16384</param>
void ValidateTexture(const fs::path &path, unsigned maximumDimension = 16384) {
	try {
		ImageValidation::Read(path, maximumDimension);
	} catch (const std::bad_alloc &) {
		throw;
	} catch (const std::exception &error) {
		throw std::runtime_error(
		    std::format("Could not import image \"{}\": {}",
		                PathUtils::ToUtf8(path), error.what()));
	}
}

/// <summary>
/// WAVを復号検証し、空間音声にはモノラルだけを受け付ける
/// </summary>
/// <param name="path">パッケージ内で確認済みの通常ファイル</param>
/// <param name="spatial">同じファイルを空間音声として使う物体があるか</param>
void ValidateAudio(const fs::path &path, bool spatial) {
	WaveData wave;
	std::string error;

	if (!WaveReader::Load(path, wave, error)) {
		throw std::runtime_error(
		    std::format("Could not import audio \"{}\": {}",
		                PathUtils::ToUtf8(path), error));
	}

	if (spatial && wave.channels != 1) {
		throw std::runtime_error(
		    "Spatial Audio Source needs a mono WAV clip: " +
		    PathUtils::ToUtf8(path));
	}
}

/// <summary>
/// Luaの構文を実行せず確認し、取り込めない理由を報告する
/// </summary>
/// <param name="path">パッケージ内で確認済みの通常ファイル</param>
void ValidateScript(const fs::path &path) {
	std::string source, error;
	if (!LuaScript::Read(path, source, error) ||
	    !LuaScript::Validate(source, error))
		throw std::runtime_error(error);
}

/// <summary>
/// 制限内のパッケージJSONを読み、途中の切り詰めや追加を検出する
/// </summary>
/// <param name="file">読み込む通常ファイル</param>
/// <returns>読み取ったバイト列。読み込み失敗や制限超過は例外</returns>
std::string ReadPackageJson(const fs::path &file) {
	const auto size = fs::file_size(file);

	if (size > SceneImporter::kMaximumSceneBytes) {
		throw std::runtime_error("The file exceeds the import size limit: " +
		                         PathUtils::ToUtf8(file));
	}

	std::ifstream input(file, std::ios::binary);
	std::string text(static_cast<std::size_t>(size), '\0');
	if (!input ||
	    !input.read(text.data(), static_cast<std::streamsize>(text.size())) ||
	    input.peek() != std::char_traits<char>::eof()) {
		throw std::runtime_error("Could not read the complete file: " +
		                         PathUtils::ToUtf8(file));
	}
	return text;
}

void ResolvePackageReferences(Scene &scene, const fs::path &root) {
	SceneAssetReferences::Rewrite(scene, [&](const auto &path) {
		return PackageFile(root, path);
	});
}

std::string EncodeImportedAsset(const SceneDependencyGraph::Entry &entry,
                                const Scene &scene, const fs::path &destination,
                                std::string &problem) {
	std::string text;
	if (entry.prefab) {
		if (!PrefabSerializer::Serialize(scene, std::nullopt, destination, text,
		                                 problem, entry.nextSourceId))
			throw std::runtime_error(problem);
	} else if (!SceneSerializer::Serialize(scene, text)) {
		throw std::runtime_error("Could not encode an imported scene.");
	}
	return text;
}
void LoadPackageScene(const fs::path &path, const fs::path &sourceRoot, Scene &scene,
                      const char *errorMessage) {
	auto document = Json::parse(ReadPackageJson(path));
	if (!EmbeddedSceneDocument::Read(scene, document))
		throw std::runtime_error(errorMessage);
	ResolvePackageReferences(scene, sourceRoot);
}

SceneDependencyGraph::Entry ReadStartup(const SceneImportOptions &options,
                                       fs::path &sourceRoot, std::string &problem) {
	if (options.source.empty() ||
	    options.source.native().find(L'\0') != std::wstring::npos ||
	    !PathUtils::HasExtension(options.source, ".json") ||
	    !PathUtils::IsValidFileName(options.folderName)) {
		throw std::invalid_argument("Choose an exported game.json and a "
		                            "valid new Assets folder name.");
	}
	const auto source =
	    fs::canonical(PathUtils::ResolveFromExecutable(options.source));
	sourceRoot = source.parent_path();
	PackageFile(sourceRoot, source);

	GameConfig config;

	if (!config.Deserialize(ReadPackageJson(source), problem)) {
		throw std::runtime_error(problem);
	}

	const auto sceneFile = PackageFile(sourceRoot, config.scenePath);
	Scene candidate;
	LoadPackageScene(sceneFile, sourceRoot, candidate,
	                 "Could not read the exported scene. See Console for details.");
	return {.source = sceneFile,
	        .objects = std::move(candidate).TakeObjects(),
	        .lighting = candidate.GetLighting()};
}

std::vector<SceneDependencyGraph::Entry> ReadImportGraph(
    SceneDependencyGraph::Entry startup, const fs::path &sourceRoot, std::string &problem) {
	return SceneDependencyGraph::Read(std::move(startup),
	    [&](const auto &path) { return PackageFile(sourceRoot, path); },
	    [&](const auto &path, Scene &loaded) {
		    LoadPackageScene(path, sourceRoot, loaded, "Could not read an imported destination scene.");
	    },
	    [&](const auto &path, Scene &loaded, SceneObjectId &counter) {
		    if (!PrefabSerializer::Deserialize(ReadPackageJson(path), path,
		                                       loaded, problem, &counter))
			    throw std::runtime_error(problem);
		    ResolvePackageReferences(loaded, sourceRoot);
	    });
}

void RequireAvailableDestination(const fs::path &sourceRoot, const fs::path &destination) {
	if (fs::exists(destination)) {
		throw std::runtime_error(
		    "The Assets folder already exists. Choose another name.");
	}

	bool inside = false;

	try {
		PathUtils::RelativeInside(sourceRoot, destination);
		inside = true;
	} catch (const std::runtime_error &) {
	}

	if (inside) {
		throw std::runtime_error("Import into an Assets folder outside the "
		                         "source game package.");
	}
}

struct ImportAssets {
	ImportAssets(const fs::path &assets, const fs::path &resolvedRoot,
	             const fs::path &packageRoot, const fs::path &target)
	    : assetRoot(assets), root(resolvedRoot), sourceRoot(packageRoot),
	      destination(target) {}

	const fs::path &assetRoot;
	const fs::path &root;
	const fs::path &sourceRoot;
	const fs::path &destination;
	std::map<fs::path, fs::path, PathLess> files;
	std::set<fs::path, PathLess> textures, scripts, uiTextures, importedModels;
	std::map<fs::path, bool, PathLess> audio;

	fs::path AddFile(const fs::path &path);
	fs::path AssetReference(const fs::path &relative) const;
	fs::path CopyReference(const fs::path &path);
	fs::path TextureReference(const fs::path &path);
	void RewriteComponents(SceneObject &object);
	void RewriteMesh(SceneObject &object);
	void Rewrite(std::vector<SceneDependencyGraph::Entry> &graph);
	std::vector<std::pair<fs::path, std::string>>
	EncodeScenes(std::vector<SceneDependencyGraph::Entry> &graph, Scene &startup, std::string &problem) const;
	void CopyAndValidate(OutputDirectory &output) const;
};

fs::path ImportAssets::AddFile(const fs::path &path) {
	const auto file = PackageFile(sourceRoot, path);
	const auto relative = PathUtils::RelativeInside(sourceRoot, file);
	const auto [found, inserted] = files.try_emplace(relative, file);

	if (!inserted && !fs::equivalent(found->second, file)) {
		throw std::runtime_error(
		    "Imported scene assets would use the same output path.");
	}

	return relative;
}

fs::path ImportAssets::AssetReference(const fs::path &relative) const {
	return AssetFolders::MakeReference(assetRoot, destination / relative);
}

fs::path ImportAssets::CopyReference(const fs::path &path) {
	return AssetReference(AddFile(path));
}

fs::path ImportAssets::TextureReference(const fs::path &path) {
	const auto relative = AddFile(path);
	if (uiTextures.insert(relative).second)
		ValidateTexture(files.at(relative), 4096);
	return AssetReference(relative);
}

void ImportAssets::RewriteComponents(SceneObject &object) {
	if (object.image && !object.image->texture.empty())
		object.image->texture = TextureReference(object.image->texture);

	if (object.text && !object.text->fontAsset.empty())
		object.text->fontAsset = CopyReference(object.text->fontAsset);

	if (object.particleEmitter && !object.particleEmitter->texture.empty())
		object.particleEmitter->texture =
		    TextureReference(object.particleEmitter->texture);

	if (object.animationClip && object.animationClip->usesAsset &&
	    !object.animationClip->asset.empty()) {
		const auto relative = AddFile(object.animationClip->asset);
		object.animationClip->asset = AssetFolders::MakeReference(
		    root, destination / relative);
	}

	if (object.script && !object.script->asset.empty()) {
		const auto relative = AddFile(object.script->asset);
		if (scripts.insert(relative).second)
			ValidateScript(files.at(relative));
		object.script->asset = AssetReference(relative);
	}

	if (object.audioSource &&
	    !object.audioSource->clipPath.empty()) {
		auto &emitter = *object.audioSource;
		AssetDependencies::ResolveAudio(emitter.clipPath);
		const auto relative = AddFile(emitter.clipPath);
		audio[relative] |= emitter.spatial;
		emitter.clipPath = AssetReference(relative);
	}
}

void ImportAssets::RewriteMesh(SceneObject &object) {
	if (object.HasMesh()) {
		for (const auto &file : AssetDependencies::ModelFiles(
		         object.mesh->modelPath)) {
			AddFile(file);
		}

		object.mesh->modelPath = CopyReference(object.mesh->modelPath);
		importedModels.insert(object.mesh->modelPath);
	}

	if (object.meshRenderer) {
		for (auto &[slot, path] : object.meshRenderer->materials.slots) {
			(void)slot;
			const auto material = PackageFile(sourceRoot, path);
			const auto dependencies = AssetDependencies::MaterialFiles(material);
			if (dependencies.size() > 1) {
				const auto image = AddFile(dependencies[1]);
				if (textures.insert(image).second)
					ValidateTexture(files.at(image));
			}
			path = CopyReference(material);
		}
		for (auto &[slot, path] :
		     object.meshRenderer->textures.slots) {
			AssetDependencies::ResolveTexture(path);
			const auto relative = AddFile(path);

			if (textures.insert(relative).second) {
				ValidateTexture(files.at(relative));
			}

			path = AssetReference(relative);
		}
	}
}

void ImportAssets::Rewrite(std::vector<SceneDependencyGraph::Entry> &graph) {
	for (auto &entry : graph) {
		for (auto &[id, object] : entry.objects) {
			SceneAssetReferences::RewriteSceneDependencies(object, [&](const auto &path) {
				return AssetReference(PathUtils::RelativeInside(sourceRoot, path));
			});

			RewriteComponents(object);

			RewriteMesh(object);
		}
	}

	for (const auto &[relative, spatial] : audio) {
		ValidateAudio(files.at(relative), spatial);
	}
}

std::vector<std::pair<fs::path, std::string>> ImportAssets::EncodeScenes(
    std::vector<SceneDependencyGraph::Entry> &graph, Scene &startup, std::string &problem) const {
	std::vector<std::pair<fs::path, std::string>> sceneTexts;

	for (auto &entry : graph) {
		const auto relative =
		    PathUtils::RelativeInside(sourceRoot, entry.source);
		if (files.contains(relative))
			throw std::runtime_error(
			    "An imported scene path conflicts with an asset.");
		Scene loaded;
		std::move(entry).RestoreScene(loaded);
		sceneTexts.emplace_back(
		    relative, EncodeImportedAsset(entry, loaded, destination / relative, problem));
		if (&entry == &graph.front()) {
			startup.Swap(loaded);
		}
	}
	return sceneTexts;
}

void ImportAssets::CopyAndValidate(OutputDirectory &output) const {
	for (const auto &[relative, sourceFile] : files) {
		output.Copy(sourceFile, relative);
	}

	const auto copiedFile = [&](const fs::path &relative) {
		return PackageFile(destination, destination / relative);
	};
	for (const auto &relative : uiTextures)
		ValidateTexture(copiedFile(relative), 4096);
	for (const auto &relative : textures) {
		ValidateTexture(copiedFile(relative));
	}

	for (const auto &[relative, spatial] : audio) {
		ValidateAudio(copiedFile(relative), spatial);
	}

	for (const auto &relative : scripts)
		ValidateScript(copiedFile(relative));

	// コピー後も、モデルの相対参照が取り込み先の内側で完結することを確認する。
	for (const auto &model : importedModels) {
		for (const auto &file : AssetDependencies::ModelFiles(model)) {
			PackageFile(destination, file);
		}
	}
}
} // namespace

bool SceneImporter::Import(const SceneImportOptions &options, Scene &imported,
                           fs::path &createdFolder, std::string &error) {
	OutputDirectory output;

	try {
		fs::path sourceRoot;
		std::string problem;
		auto sourceScene = ReadStartup(options, sourceRoot, problem);

		const auto root = AssetFolders::Resolve(options.assetRoot, {});
		const auto destination =
		    AssetFolders::Resolve(options.assetRoot, options.folder) /
		    options.folderName;
		RequireAvailableDestination(sourceRoot, destination);

		auto folderReference = PathUtils::RelativeInside(root, destination);

		ImportAssets assets{options.assetRoot, root, sourceRoot, destination};
		auto graph = ReadImportGraph(std::move(sourceScene), sourceRoot, problem);
		assets.Rewrite(graph);

		Scene startup;
		const auto sceneTexts = assets.EncodeScenes(graph, startup, problem);

		output.Create(destination);

		assets.CopyAndValidate(output);
		for (const auto &[path, text] : sceneTexts)
			output.Text(path, text);
		output.Complete();
		imported.AdoptValidated(startup);
		createdFolder.swap(folderReference);
		error.clear();
		return true;
	} catch (const std::exception &exception) {
		error = exception.what();
		error += output.Cleanup();
		return false;
	} catch (...) {
		error = "An unknown error interrupted scene import.";
		error += output.Cleanup();
		return false;
	}
}
