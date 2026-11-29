#include "scene/SceneDocument.h"

#include "core/Logger.h"
#include "platform/windows/FileUtils.h"
#include "platform/windows/PathUtils.h"
#include "scene/SceneSerializer.h"

#include <exception>
#include <format>

namespace {
/// <summary>
/// 保存時の外部変更確認と、読み込みに使用するファイル内容を取得する
/// </summary>
/// <param name="path">読み込む絶対パス</param>
/// <returns>ファイルの内容。開けない場合や読み取り失敗は例外</returns>
std::string ReadSceneText(const std::filesystem::path &path) {
	return FileUtils::ReadText(
	    path, "Could not read the scene file. It may be missing or locked. "
	          "Use Save As or Save Copy to a different file.");
}
} // namespace

Scene &SceneDocument::GetScene() {
	return scene_;
}

const Scene &SceneDocument::GetScene() const {
	return scene_;
}

const std::filesystem::path &SceneDocument::GetFilePath() const {
	return file_.path;
}

const std::string &SceneDocument::GetError() const {
	return error_;
}

EditorHistory &SceneDocument::GetHistory() {
	return history_;
}

const EditorHistory &SceneDocument::GetHistory() const {
	return history_;
}

bool SceneDocument::IsModified() const {
	return history_.IsModified();
}

void SceneDocument::SetProjectRoot(std::filesystem::path root) {
	projectRoot_.swap(root);
}

bool SceneDocument::MatchesSavedText(std::string_view text) const {
	return file_.savedText == text;
}

void SceneDocument::ApplyAssetRename(Scene &scene, std::filesystem::path path,
                                    std::string *savedText,
                                    EditorHistory::PreparedAssetRewrite preparedHistory) {
	scene_.Swap(scene);
	file_.path.swap(path);

	if (savedText) {
		file_.savedText.swap(*savedText);
	}

	history_.ApplyAssetRewrite(std::move(preparedHistory));
}

void SceneDocument::ClearFileAssociation() {
	file_ = {};
	error_.clear();
}

void SceneDocument::New() {
	scene_.Clear();
	ClearFileAssociation();
	history_.Reset();
}

void SceneDocument::SetUntitled() {
	ClearFileAssociation();
	history_.Reset(/*modified=*/true);
}

bool SceneDocument::Open(const std::filesystem::path &filePath) {
	try {
		FileAssociation openedFile;
		openedFile.path = PathUtils::ResolveFromExecutable(filePath);

		if (openedFile.path.native().find(L'\0') != std::wstring::npos) {
			error_ = "Choose a valid scene path.";
			return false;
		}

		openedFile.savedText = ReadSceneText(openedFile.path);

		Scene candidate;
		if (!SceneSerializer::Deserialize(candidate, openedFile.savedText, openedFile.path,
		                                  &openedFile.loadedProjectRoot, &error_)) {
			if (error_.empty())
				error_ = "The scene hierarchy did not pass validation.";
			return false;
		}

		// 発行済みIDを引き継ぎ、検証済みのシーンを反映する。
		scene_.AdoptValidated(candidate);

		// 読み込み成功後に、保存先と変更状態を更新する
		file_ = std::move(openedFile);
		history_.Reset();
		error_.clear();
		return true;
	} catch (const std::exception &error) {
		error_ = error.what();
		Logger::Error(std::format("SceneDocument::Open: {}", error_));
		return false;
	}
}

bool SceneDocument::Save() {
	if (file_.path.empty()) {
		error_ = "Choose a scene destination with Save As first.";
		Logger::Error("SceneDocument::Save: 保存先が未指定です。");
		return false;
	}

	return SaveTo(file_.path, SaveMode::ALLOW_OVERWRITE);
}

bool SceneDocument::CheckSaveDestination(const std::filesystem::path &path,
                                         SaveMode mode) {
	const bool isCopy = mode == SaveMode::COPY;
	constexpr auto copyConflict =
	    "Choose a copy destination that does not conflict with the active scene.";
	const auto rejectDestination = [&](const char *message) {
		error_ = isCopy ? copyConflict : message;
		return false;
	};
	if (path.native().find(L'\0') != std::wstring::npos)
		return rejectDestination("Choose a valid scene path.");
	if (file_.path.empty())
		return true;

	// 一時ファイルも編集中のファイルと同じ実体を指してはいけない。
	if (PathUtils::IsSameFile(FileUtils::AtomicWriteTemporaryPath(path), file_.path))
		return rejectDestination("Choose another destination. This name conflicts with the active scene.");
	if (!PathUtils::IsSameFile(path, file_.path))
		return true;
	if (isCopy)
		return rejectDestination(copyConflict);

	// 元ファイルの読み込みや比較で例外が起きた場合も競合として扱う。
	file_.saveConflict = true;
	if (!MatchesSavedText(ReadSceneText(path))) {
		return rejectDestination(
		    "The scene changed outside the editor. Save a copy of "
		    "your edits or reload the scene from disk.");
	}
	file_.saveConflict = false;
	return true;
}

bool SceneDocument::SaveCopy(const std::filesystem::path &filePath) {
	return SaveTo(filePath, SaveMode::COPY);
}

bool SceneDocument::SaveAs(const std::filesystem::path &filePath, bool overwrite) {
	return SaveTo(filePath, overwrite ? SaveMode::ALLOW_OVERWRITE : SaveMode::NO_OVERWRITE);
}

bool SceneDocument::SaveTo(const std::filesystem::path &filePath,
                           SaveMode mode) {
	const bool isCopy = mode == SaveMode::COPY;
	if (!isCopy)
		file_.saveConflict = false;

	try {
		auto resolvedPath = PathUtils::ResolveFromExecutable(filePath);

		if (!CheckSaveDestination(resolvedPath, mode)) {
			if (isCopy)
				Logger::Error("SceneDocument::SaveCopy: "
				              "現在の保存先とは別の有効なパスを指定してください。");
			return false;
		}

		// 名前の空欄処理などを、保存するデータへ先に反映する。
		history_.CommitEdit();
		const auto &root = projectRoot_.empty() ? file_.loadedProjectRoot : projectRoot_;
		std::string savedText;
		if (!SceneSerializer::Save(scene_, resolvedPath, root,
		                           isCopy ? nullptr : &savedText,
		                           mode == SaveMode::ALLOW_OVERWRITE, &error_)) {
			error_ = std::format("Could not save {} to {}.\n{}",
			                     isCopy ? "a scene copy" : "the scene",
			                     PathUtils::ToUtf8(resolvedPath), error_);
			return false;
		}

		// 保存成功後に、保存先と保存地点を更新する
		if (!isCopy) {
			file_.path.swap(resolvedPath);
			file_.savedText.swap(savedText);
			history_.MarkSaved();
		}
		error_.clear();

		return true;
	} catch (const std::exception &error) {
		error_ = error.what();
		Logger::Error(std::format("SceneDocument::{}: {}",
		                          isCopy ? "SaveCopy" : "SaveAs", error_));
		return false;
	}
}
