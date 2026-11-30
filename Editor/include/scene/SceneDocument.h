#pragma once

#include "history/EditorHistory.h"
#include "scene/Scene.h"

#include <filesystem>
#include <string>
#include <string_view>

/// <summary>
/// 編集中のシーン・保存先・未保存の変更を管理する
/// </summary>
class SceneDocument {
  public:
	SceneDocument() = default;

	SceneDocument(const SceneDocument &) = delete;
	SceneDocument &operator=(const SceneDocument &) = delete;

	/// <summary>
	/// 編集対象のシーンを取得する
	/// </summary>
	/// <returns>シーンへの参照。編集後はMarkModifiedを呼び出す</returns>
	Scene &GetScene();

	/// <summary>
	/// 読み取り専用のシーンを取得する
	/// </summary>
	/// <returns>シーンへの読み取り専用参照</returns>
	const Scene &GetScene() const;

	/// <summary>
	/// 現在の保存先を取得する
	/// </summary>
	/// <returns>保存先の絶対パス。未保存の場合は空のパス</returns>
	const std::filesystem::path &GetFilePath() const;

	/// <summary>
	/// 最後の読み込み・保存の失敗理由を取得する
	/// </summary>
	/// <returns>エラー文。Newまたは操作成功後は空</returns>
	const std::string &GetError() const;

	/// <summary>
	/// 直前のSaveまたはSaveAsで、元ファイルの外部変更や読み取り失敗を検出したか
	/// </summary>
	bool HasSaveConflict() const { return file_.saveConflict; }

	/// <summary>
	/// 未保存の変更があるか取得する
	/// </summary>
	/// <returns>true:変更あり false:変更なし</returns>
	bool IsModified() const;

	/// <summary>
	/// 保存時に素材参照を相対化するプロジェクトのルートを指定する
	/// </summary>
	void SetProjectRoot(std::filesystem::path root);

	/// <summary>
	/// 保存済みファイルの内容が開いている時点の記録と一致するか確認する
	/// </summary>
	bool MatchesSavedText(std::string_view text) const;

	/// <summary>
	/// ファイル名の変更と、準備済みのシーン・履歴の参照書き換えを反映する
	/// </summary>
	void ApplyAssetRename(Scene &scene, std::filesystem::path path,
	                      std::string *savedText, EditorHistory::PreparedAssetRewrite preparedHistory);

	/// <summary>
	/// 空のシーンを作成し、保存先と変更状態をクリアする
	/// </summary>
	void New();

	/// <summary>
	/// 現在のシーンを保持し、保存先と編集履歴を切り離して未保存の新規シーンとして扱う
	/// </summary>
	/// <remarks>取り込みなどでシーンを置き換えた後に呼ぶ。空のシーンも保存確認の対象にする</remarks>
	void SetUntitled();

	/// <summary>
	/// ファイルを読み込み、形式とシーンの検証に成功した場合だけ反映する
	/// </summary>
	/// <param name="filePath">読み込むファイルのパス</param>
	/// <returns>true:成功 false:読み込み・検証の失敗。シーンと編集履歴と保存状態は保持する</returns>
	bool Open(const std::filesystem::path &filePath);

	/// <summary>
	/// 現在の保存先が前回の読み込み・保存時と同じ内容の場合だけ保存する
	/// </summary>
	/// <returns>true:成功 false:保存先が未指定、外部変更・削除・読み取り失敗、または保存失敗</returns>
	bool Save();

	/// <summary>
	/// 指定先へ保存する。現在の保存先と同じファイルは外部変更を確認し、成功時だけ保存先を変更する
	/// </summary>
	/// <param name="filePath">保存先のファイルパス</param>
	/// <param name="overwrite">保存先に既存ファイルがある場合に置き換えるか</param>
	/// <returns>true:成功 false:保存失敗</returns>
	bool SaveAs(const std::filesystem::path &filePath, bool overwrite = true);

	/// <summary>
	/// 編集を確定し、現在の保存先と保存地点を保持したまま別ファイルへ保存する
	/// </summary>
	/// <param name="filePath">コピー先のファイルパス。現在の保存先の別名は使用できない</param>
	/// <returns>true:成功 false:コピー先が既に存在する、無効、または保存失敗</returns>
	bool SaveCopy(const std::filesystem::path &filePath);

	/// <summary>
	/// 編集中のシーンに対応する履歴を取得する
	/// </summary>
	/// <returns>編集履歴への参照</returns>
	EditorHistory &GetHistory();

	/// <summary>
	/// 読み取り専用の編集履歴を取得する
	/// </summary>
	/// <returns>編集履歴への読み取り専用参照</returns>
	const EditorHistory &GetHistory() const;

  private:
	// コピー保存だけは、成功しても編集中のファイルとの関連付けを変更しない。
	enum class SaveMode { ALLOW_OVERWRITE, NO_OVERWRITE, COPY };

	bool CheckSaveDestination(const std::filesystem::path &path, bool isCopy);
	bool CheckActiveFileUnchanged(const std::filesystem::path &path);
	bool SaveTo(const std::filesystem::path &path, SaveMode mode);

	Scene scene_;
	EditorHistory history_{scene_};

	struct FileAssociation {
		std::filesystem::path path;
		std::filesystem::path loadedProjectRoot;
		// 外部変更を検出するため、最後に読み込んだか書き込んだファイルの内容を保持する。
		std::string diskSnapshot;
		bool saveConflict = false;
	};
	void ResetDocumentState(FileAssociation file, bool modified = false);

	FileAssociation file_;
	std::filesystem::path projectRoot_;
	std::string error_;
};
