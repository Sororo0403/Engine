#include "scene/SceneDocument.h"

#include "core/Logger.h"
#include "platform/windows/FileUtils.h"
#include "platform/windows/PathUtils.h"
#include "scene/SceneSerializer.h"

#include <exception>
#include <format>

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
	return file_.diskSnapshot == text;
}

void SceneDocument::ApplyAssetRename(Scene &scene, std::filesystem::path path,
                                    std::string *savedText,
                                    EditorHistory::PreparedAssetRewrite preparedHistory) {
	scene_.Swap(scene);
	file_.path.swap(path);

	if (savedText) {
		file_.diskSnapshot.swap(*savedText);
	}

	history_.ApplyAssetRewrite(std::move(preparedHistory));
}

void SceneDocument::ResetDocumentState(FileAssociation file, bool modified) {
	file_ = std::move(file);
	history_.Reset(modified);
	error_.clear();
}

void SceneDocument::New() {
	scene_.Clear();
	ResetDocumentState({});
}

void SceneDocument::SetUntitled() {
	ResetDocumentState({}, /*modified=*/true);
}

bool SceneDocument::Open(const std::filesystem::path &filePath) {
	FileAssociation openedFile;
	try {
		openedFile.path = PathUtils::ResolveFromExecutable(filePath);

		if (openedFile.path.native().find(L'\0') != std::wstring::npos) {
			error_ = "Choose a valid scene path.";
			return false;
		}

		openedFile.diskSnapshot = FileUtils::ReadText(
		    openedFile.path, "Could not open the scene file. It may be missing or locked.");

		// デシリアライザーは検証完了後にだけシーンへ反映する。
		if (!SceneSerializer::Deserialize(scene_, openedFile.diskSnapshot, openedFile.path,
		                                  &openedFile.loadedProjectRoot, &error_)) {
			if (error_.empty())
				error_ = "The scene hierarchy did not pass validation.";
			return false;
		}
	} catch (const std::exception &error) {
		error_ = error.what();
		Logger::Error(std::format("SceneDocument::Open: {}", error_));
		return false;
	}

	// 読み込みに成功したシーンを、編集中のファイルと履歴の新しい起点にする。
	ResetDocumentState(std::move(openedFile));
	return true;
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
                                         bool isCopy) {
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

	return CheckActiveFileUnchanged(path);
}

bool SceneDocument::CheckActiveFileUnchanged(const std::filesystem::path &path) {
	// 保存時と同じ内容を読めるまでは、編集中のファイルとの競合として扱う。
	file_.saveConflict = true;
	const auto diskText = FileUtils::ReadText(
	    path, "Could not read the scene file. It may be missing or locked. "
	          "Use Save As or Save Copy to a different file.");
	if (!MatchesSavedText(diskText)) {
		error_ = "The scene changed outside the editor. Save a copy of "
		         "your edits or reload the scene from disk.";
		return false;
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

	std::filesystem::path resolvedPath;
	std::string savedText;
	try {
		resolvedPath = PathUtils::ResolveFromExecutable(filePath);

		if (!CheckSaveDestination(resolvedPath, isCopy)) {
			if (isCopy)
				Logger::Error("SceneDocument::SaveCopy: "
				              "現在の保存先とは別の有効なパスを指定してください。");
			return false;
		}

		// 名前の空欄処理などを、保存するデータへ先に反映する。
		history_.CommitEdit();
		const auto &root = projectRoot_.empty() ? file_.loadedProjectRoot : projectRoot_;
		if (!SceneSerializer::Save(scene_, resolvedPath, root,
		                           isCopy ? nullptr : &savedText,
		                           mode == SaveMode::ALLOW_OVERWRITE, &error_)) {
			error_ = std::format("Could not save {} to {}.\n{}",
			                     isCopy ? "a scene copy" : "the scene",
			                     PathUtils::ToUtf8(resolvedPath), error_);
			return false;
		}
	} catch (const std::exception &error) {
		error_ = error.what();
		Logger::Error(std::format("SceneDocument::{}: {}",
		                          isCopy ? "SaveCopy" : "SaveAs", error_));
		return false;
	}

	// ファイルの書き込みが完了してから、編集中のファイルと保存地点を更新する。
	if (!isCopy) {
		file_.path.swap(resolvedPath);
		file_.diskSnapshot.swap(savedText);
		history_.MarkSaved();
	}
	error_.clear();
	return true;
}
