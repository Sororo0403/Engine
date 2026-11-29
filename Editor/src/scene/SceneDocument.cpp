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
	return filePath_;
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
	return savedText_ == text;
}

void SceneDocument::ApplyAssetRename(Scene &scene, std::filesystem::path path,
                                    std::string *savedText,
                                    EditorHistory &preparedHistory) {
	scene_.Swap(scene);
	filePath_.swap(path);

	if (savedText) {
		savedText_.swap(*savedText);
	}

	history_.ApplyAssetRewrite(preparedHistory);
}

void SceneDocument::ClearFileAssociation() {
	filePath_.clear();
	fileProjectRoot_.clear();
	savedText_.clear();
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

bool SceneDocument::Open(const std::filesystem::path &filePath,
                         const std::function<bool(const Scene &)> &validate) {
	try {
		auto resolvedPath = PathUtils::ResolveFromExecutable(filePath);

		if (resolvedPath.native().find(L'\0') != std::wstring::npos) {
			error_ = "Choose a valid scene path.";
			return false;
		}

		auto sourceText = ReadSceneText(resolvedPath);
		std::filesystem::path projectRoot;
		std::string loadError;

		// 発行済みIDは引き継ぎ、読み込みと事前確認に成功してから置き換える。
		Scene candidate;
		candidate.PreserveIssuedIds(scene_);
		if (!SceneSerializer::Deserialize(candidate, sourceText, resolvedPath,
		                                  &projectRoot, &loadError)) {
			error_ = loadError.empty() ? "The scene hierarchy did not pass validation."
			                          : std::move(loadError);
			return false;
		}

		if (validate && !validate(candidate)) {
			error_ = "The scene did not pass validation.";
			Logger::Error("SceneDocument::Open: シーンの事前確認に失敗しました。");
			return false;
		}

		scene_.AdoptValidated(candidate);

		// 読み込み成功後に、保存先と変更状態を更新する
		filePath_.swap(resolvedPath);
		fileProjectRoot_.swap(projectRoot);
		savedText_.swap(sourceText);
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
	if (filePath_.empty()) {
		saveConflict_ = false;
		error_ = "Choose a scene destination with Save As first.";
		Logger::Error("SceneDocument::Save: 保存先が未指定です。");
		return false;
	}

	return SaveAs(filePath_);
}

bool SceneDocument::CheckSaveDestination(const std::filesystem::path &path,
                                         SaveMode mode) {
	const bool isCopy = mode == SaveMode::COPY;
	constexpr auto copyConflict =
	    "Choose a copy destination that does not conflict with the active scene.";
	if (path.native().find(L'\0') != std::wstring::npos) {
		error_ = isCopy ? copyConflict : "Choose a valid scene path.";
		return false;
	}
	if (filePath_.empty())
		return true;

	// 一時ファイルも編集中のファイルと同じ実体を指してはいけない。
	if (PathUtils::IsSameFile(FileUtils::AtomicWriteTemporaryPath(path), filePath_)) {
		error_ = isCopy ? copyConflict
		                : "Choose another destination. This name conflicts with the active scene.";
		return false;
	}
	if (!PathUtils::IsSameFile(path, filePath_))
		return true;
	if (isCopy) {
		error_ = copyConflict;
		return false;
	}

	// 元ファイルを読めなかった場合も、外部変更として扱う。
	saveConflict_ = true;
	if (ReadSceneText(path) != savedText_) {
		error_ = "The scene changed outside the editor. Save a copy of "
		         "your edits or reload the scene from disk.";
		return false;
	}
	saveConflict_ = false;
	return true;
}

bool SceneDocument::SaveCopy(const std::filesystem::path &filePath) {
	return SaveTo(filePath, SaveMode::COPY);
}

bool SceneDocument::SaveAs(const std::filesystem::path &filePath, bool overwrite) {
	return SaveTo(filePath, overwrite ? SaveMode::REPLACE : SaveMode::CREATE);
}

bool SceneDocument::SaveTo(const std::filesystem::path &filePath,
                           SaveMode mode) {
	const bool isCopy = mode == SaveMode::COPY;
	if (!isCopy)
		saveConflict_ = false;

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
		const auto &root = projectRoot_.empty() ? fileProjectRoot_ : projectRoot_;
		std::string savedText;
		if (!SceneSerializer::Save(scene_, resolvedPath, root,
		                           isCopy ? nullptr : &savedText,
		                           mode == SaveMode::REPLACE, &error_)) {
			error_ = std::format("Could not save {} to {}.\n{}",
			                     isCopy ? "a scene copy" : "the scene",
			                     PathUtils::ToUtf8(resolvedPath), error_);
			return false;
		}

		// 保存成功後に、保存先と保存地点を更新する
		if (!isCopy) {
			filePath_.swap(resolvedPath);
			savedText_.swap(savedText);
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
