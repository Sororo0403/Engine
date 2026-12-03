#pragma once

#include "dialogs/FileDialog.h"
class AssetDatabase;
class ImGuiSystem;
class ModelManager;

enum class AssetImportKind { MODEL, TEXTURE, AUDIO };

enum class AssetImportResult { NONE, CANCELLED, ACCEPTED };

/// <summary>
/// 外部のモデル・画像・WAV音声を、開いている Assets フォルダへ取り込む
/// </summary>
class AssetImportDialog {
  public:
	/// <summary>
	/// 現在の Assets フォルダを取り込み先として、取り込み画面の表示を予約する
	/// </summary>
	/// <param name="assets">素材の検索先</param>
	/// <param name="folder">検索先を基準にした取り込み先。空は検索先自身</param>
	void Show(const AssetDatabase &assets, const std::filesystem::path &folder, AssetImportKind kind);

	/// <summary>
	/// モデル・画像・WAV音声選択と取り込みを表示する。失敗時は画面と入力値を保持する
	/// </summary>
	/// <param name="ui">フレーム開始済みのUI</param>
	/// <returns>入力中・取消・取り込み完了</returns>
	AssetImportResult Draw(const ImGuiSystem &ui, ModelManager &models);

	/// <summary>
	/// 最後に取り込んだ素材の参照を取得する
	/// </summary>
	/// <returns>ACCEPTED後に使用できるScene用の素材パス。検索先が絶対指定なら絶対参照</returns>
	const std::filesystem::path &GetImportedPath() const;

  private:
	void DrawSourceFolder(const ImGuiSystem &ui);
	AssetImportResult DrawActions(const ImGuiSystem &ui, ModelManager &models);
	void UpdateSourcePicker(const ImGuiSystem &ui);

	AssetImportKind kind_ = AssetImportKind::MODEL;
	std::filesystem::path source_, sourceRoot_, assetRoot_, folder_;
	FileDialog picker_;
	std::filesystem::path imported_;
	std::string name_, error_;
	bool opening_ = false, selecting_ = false;
};
