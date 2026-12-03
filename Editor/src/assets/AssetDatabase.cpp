#include "assets/AssetDatabase.h"
#include "assets/AssetDragDrop.h"

#include "core/Logger.h"
#include "platform/windows/PathUtils.h"

#include <algorithm>
#include <array>
#include <exception>
#include <format>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace {
using AssetKind = AssetDragDrop::Kind;

/// <summary>
/// プロジェクトのシーンフォルダから標準のシーンファイル名を持つ候補を集める
/// </summary>
std::vector<std::filesystem::path> ReadProjectScenes(const std::filesystem::path &directory) {
	std::vector<std::filesystem::path> scenes;
	if (directory.empty()) {
		return scenes;
	}

	std::error_code error;
	const auto entries = std::filesystem::recursive_directory_iterator(directory, error);
	if (error && error != std::errc::no_such_file_or_directory) {
		throw std::filesystem::filesystem_error("Could not read project scenes", directory, error);
	}

	for (const auto &entry : entries) {
		const auto &path = entry.path();
		if (entry.is_regular_file() && AssetDragDrop::MatchesFileKind(path, AssetKind::SCENE)) {
			scenes.push_back(path);
		}
	}
	std::sort(scenes.begin(), scenes.end());
	return scenes;
}
} // namespace

AssetDatabase::AssetDatabase(std::filesystem::path rootDirectory,
                             std::filesystem::path sceneDirectory)
    : rootDirectory_(rootDirectory.lexically_normal()),
      sceneDirectory_(std::move(sceneDirectory)) {
}

namespace {

struct ScannedAssets {
	std::vector<std::filesystem::path> models;
	std::vector<std::filesystem::path> textures, materials;
	std::vector<std::filesystem::path> audioClips;
	std::vector<std::filesystem::path> scenes;
	std::vector<std::filesystem::path> scripts, animationClips;
	std::vector<std::filesystem::path> prefabs;
	std::vector<std::filesystem::path> directories;
};

void CollectAssetFile(const std::filesystem::path &path, const auto &reference,
                      ScannedAssets &files) {
	if (AssetDragDrop::MatchesFileKind(path, AssetKind::SCRIPT))
		files.scripts.push_back(reference(path));
	if (AssetDragDrop::MatchesFileKind(path, AssetKind::ANIMATION_CLIP))
		files.animationClips.push_back(reference(path));
	if (AssetDragDrop::MatchesFileKind(path, AssetKind::AUDIO))
		files.audioClips.push_back(reference(path));

	if (AssetDragDrop::MatchesFileKind(path, AssetKind::MATERIAL))
		files.materials.push_back(reference(path));

	if (AssetDragDrop::MatchesFileKind(path, AssetKind::TEXTURE)) {
		files.textures.push_back(reference(path));
	}

	if (AssetDragDrop::MatchesFileKind(path, AssetKind::PREFAB)) {
		files.prefabs.push_back(reference(path));
	}

	// 一覧の検索ではJSONを読み込まず、標準の名前を持つ候補だけを扱う。
	if (AssetDragDrop::MatchesFileKind(path, AssetKind::SCENE)) {
		files.scenes.push_back(reference(path));
	}

	if (AssetDragDrop::MatchesFileKind(path, AssetKind::MODEL)) {
		// 検索先の指定方法を保ち、外部フォルダは実行ファイルの移動に依存させない。
		auto assetPath = reference(path);

		if (assetPath.empty()) {
			throw std::runtime_error(
			    "モデルの参照パスを作成できませんでした。");
		}

		files.models.push_back(std::move(assetPath));
	}
}

ScannedAssets ScanAssetDirectory(const std::filesystem::path &root, const auto &reference) {
	ScannedAssets files;
	std::error_code error;
	std::filesystem::recursive_directory_iterator iterator(root, error);
	const std::filesystem::recursive_directory_iterator end;

	while (!error && iterator != end) {
		const auto &entry = *iterator;

		std::error_code typeError;
		const auto status = entry.status(typeError);
		if (typeError) {
			throw std::system_error(
			    typeError, "アセットの種類を確認できませんでした。");
		}
		if (std::filesystem::is_directory(status)) {
			files.directories.push_back(reference(entry.path()));
		} else if (std::filesystem::is_regular_file(status)) {
			CollectAssetFile(entry.path(), reference, files);
		}

		iterator.increment(error);
	}

	if (error) {
		throw std::system_error(error, "アセットの検索に失敗しました。");
	}
	return files;
}

} // namespace

bool AssetDatabase::Refresh() {
	try {
		if (rootDirectory_.empty() ||
		    rootDirectory_.native().find(L'\0') != std::wstring::npos ||
		    (rootDirectory_.has_root_path() && !rootDirectory_.is_absolute())) {
			throw std::invalid_argument("検索先には絶対パスか実行ファイル基準の"
			                            "相対パスを指定してください。");
		}

		const auto root =
		    rootDirectory_.is_absolute()
		        ? std::filesystem::canonical(rootDirectory_)
		        : PathUtils::ResolveFromExecutable(rootDirectory_);
		auto selectedRoot =
		    rootDirectory_.is_absolute() ? root : rootDirectory_;

		const auto executableDirectory = PathUtils::GetExecutableDirectory();

		if (executableDirectory.empty()) {
			throw std::runtime_error(
			    "実行ファイルのフォルダを取得できませんでした。");
		}

		std::error_code error;

		if (!std::filesystem::is_directory(root, error)) {
			if (error) {
				throw std::system_error(
				    error, "アセットフォルダを確認できませんでした。");
			}

			throw std::runtime_error("アセットフォルダが存在しません。");
		}

		const auto reference = [&](const std::filesystem::path &path) {
			return selectedRoot.is_absolute()
			           ? path
			           : path.lexically_relative(executableDirectory);
		};

		auto files = ScanAssetDirectory(root, reference);

		auto projectScenes = ReadProjectScenes(sceneDirectory_);

		std::sort(files.models.begin(), files.models.end());
		std::sort(files.textures.begin(), files.textures.end());
		std::sort(files.materials.begin(), files.materials.end());
		std::sort(files.audioClips.begin(), files.audioClips.end());
		std::sort(files.scenes.begin(), files.scenes.end());
		std::sort(files.scripts.begin(), files.scripts.end());
		std::sort(files.animationClips.begin(), files.animationClips.end());
		std::sort(files.prefabs.begin(), files.prefabs.end());
		std::sort(files.directories.begin(), files.directories.end());

		rootDirectory_.swap(selectedRoot);
		models_.swap(files.models);
		textures_.swap(files.textures);
		materials_.swap(files.materials);
		audioClips_.swap(files.audioClips);
		scenes_.swap(files.scenes);
		projectScenes_.swap(projectScenes);
		scripts_.swap(files.scripts);
		animationClips_.swap(files.animationClips);
		prefabs_.swap(files.prefabs);
		directories_.swap(files.directories);
		error_.clear();
		return true;
	} catch (const std::exception &error) {
		error_ = error.what();

		Logger::Error(std::format("AssetDatabase::Refresh: {}", error_));
		return false;
	}
}

bool AssetDatabase::RefreshProjectScenes(std::string &error) {
	try {
		projectScenes_ = ReadProjectScenes(sceneDirectory_);
		error.clear();
		return true;
	} catch (const std::exception &failure) {
		error = failure.what();
		return false;
	}
}

const std::filesystem::path &AssetDatabase::GetRootDirectory() const {
	return rootDirectory_;
}

const std::vector<std::filesystem::path> &AssetDatabase::GetModels() const {
	return models_;
}

const std::string &AssetDatabase::GetError() const {
	return error_;
}

const std::vector<std::filesystem::path> &
AssetDatabase::GetDirectories() const {
	return directories_;
}

void AssetDatabase::Clear() {
	models_.clear();
	textures_.clear();
	materials_.clear();
	audioClips_.clear();
	scenes_.clear();
	projectScenes_.clear();
	scripts_.clear();
	animationClips_.clear();
	prefabs_.clear();
	directories_.clear();
	error_.clear();
}

const std::vector<std::filesystem::path> &AssetDatabase::GetTextures() const {
	return textures_;
}

const std::vector<std::filesystem::path> &AssetDatabase::GetPrefabs() const {
	return prefabs_;
}

const std::vector<std::filesystem::path> &AssetDatabase::GetScenes() const {
	return scenes_;
}

const std::vector<std::filesystem::path> &AssetDatabase::GetSceneTargets() const {
	return sceneDirectory_.empty() ? scenes_ : projectScenes_;
}

const std::vector<std::filesystem::path> &AssetDatabase::GetAudioClips() const {
	return audioClips_;
}

const std::vector<std::filesystem::path> &AssetDatabase::GetAnimationClips() const {
	return animationClips_;
}

const std::vector<std::filesystem::path> &AssetDatabase::GetScripts() const {
	return scripts_;
}
