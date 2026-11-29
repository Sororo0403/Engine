#pragma once

#include "gameplay/GameActionBinding.h"
#include "gameplay/GameInputBindings.h"
#include "graphics/lighting/LightingSettings.h"
#include "graphics/camera/CameraPose.h"
#include <array>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

enum class GameScriptSaveLocation { GAME, EDITOR_TEST };

/// <summary>
/// 出力したゲームの起動シーン・ウィンドウ・カメラ・操作キー・ゲームパッド・照明の初期設定
/// </summary>
struct GameConfig {
	/// <summary>
	/// 読み込みと保存に使用する現行形式のバージョン
	/// </summary>
	static constexpr int kCurrentVersion = 19;

	std::string title = "Game";
	int width = 1280, height = 720;
	std::filesystem::path scenePath = L"resources/game/scene.json";
	CameraPose fallbackCamera{};
	GameInputBindings input;
	std::vector<GameActionBinding> actions;
	LightingSettings lighting;
	bool cameraRelativeMovement = false;
	bool gamepadEnabled = true;
	bool fullscreen = false;
	bool verticalSync = true;
	// 0は従来設定。正の値は全シミュレーションへ渡す経過時間の上限（秒）。
	float frameTimeLimit = 0.0f;
	std::array<float, 3> rigidBodyGravity{0, -9.8f, 0};
	static constexpr float kMinimumFrameTimeLimit = .001f;
	static constexpr float kMaximumFrameTimeLimit = .1f;
	static bool IsValidFrameTimeLimit(float limit);

	/// <summary>
	/// ユーザー設定の保存先を識別するIDと、保存するスクリプト共有テーブルのキー
	/// </summary>
	std::string settingsId;
	std::vector<std::string> persistentScriptKeys;

	bool HasPersistentScriptSettings() const {
		return !settingsId.empty() && !persistentScriptKeys.empty();
	}

	/// <summary>
	/// ゲームのセーブ先を取得する。保存が未設定、または保存先が取得できないときは空
	/// </summary>
	std::filesystem::path GetScriptSettingsPath(GameScriptSaveLocation location) const;

	/// 起動モードに応じたセーブ先を調べ、共有データを読む。読み込み失敗時も判明したパスを返す。
	bool LoadStartupScriptSettings(GameScriptSaveLocation location, std::filesystem::path &path,
	                               std::string &settings, std::string &error) const;

	/// <summary>
	/// セーブを読み、設定されたキーの値だけを取り出す。ファイルが未作成なら空のJSONを返す
	/// </summary>
	bool LoadScriptSettings(const std::filesystem::path &path, std::string &settings,
	                        std::string &error) const;

	/// <summary>
	/// SelectScriptSettingsの結果を、読み込み可能なサイズの場合だけ保存する。
	/// </summary>
	static bool SaveScriptSettings(const std::filesystem::path &path,
	                               std::string_view settings, std::string &error);

	/// <summary>
	/// スクリプトの共有データから保存対象の値だけをJSONに変換する
	/// </summary>
	/// <returns>共有データがJSONオブジェクトでなければ空のoptional</returns>
	std::optional<std::string> SelectScriptSettings(std::string_view data) const;

	/// <summary>
	/// 起動値と、パッケージ内を指す相対シーンパスを確認する
	/// </summary>
	/// <returns>true:有効 false:範囲外またはパス・カメラ・照明が無効</returns>
	bool IsValid() const;

	/// <summary>
	/// ウィンドウのタイトルに使用できるUTF-8文字列か確認する
	/// </summary>
	bool HasValidWindowTitle() const;

	/// <summary>
	/// ウィンドウの幅または高さが有効な範囲内か確認する
	/// </summary>
	static bool IsValidWindowDimension(int value);
	static constexpr int kMinimumWindowDimension = 1;
	static constexpr int kMaximumWindowDimension = 8192;

	/// 試遊と配布版で使用する操作割り当てを検証する。
	bool HasValidInputSettings() const;

	/// <summary>
	/// シーン、カメラ、入力、照明、永続化の起動設定を検証する
	/// </summary>
	bool HasValidStartupSettings() const;

	/// <summary>
	/// 起動設定を検証し、ファイルへ書き込まず現在の形式のJSON文字列に変換する
	/// </summary>
	/// <param name="text">成功時に置き換えるJSON文字列。失敗時は保持する</param>
	/// <param name="error">失敗理由。成功時は空</param>
	/// <returns>true:成功 false:設定が無効</returns>
	bool Serialize(std::string &text, std::string &error) const;

	/// <summary>
	/// 起動設定を新規の一時ファイルへ書き込み、完了後に保存先を置き換える
	/// </summary>
	/// <param name="path">書き込み先。相対パスは作業ディレクトリ基準。親フォルダは事前に作成する</param>
	/// <param name="error">失敗理由。成功時は空</param>
	/// <param name="overwrite">既存の保存先を置き換えるか</param>
	/// <returns>true:成功 false:設定またはファイル操作が無効</returns>
	bool Save(const std::filesystem::path &path, std::string &error,
	          bool overwrite = true) const;

	/// <summary>
	/// 現行バージョンの起動設定を読み込み、全設定の検証成功後だけ現在値を置き換える
	/// </summary>
	/// <param name="path">読み込む設定ファイル</param>
	/// <param name="error">失敗理由。成功時は空</param>
	/// <returns>true:成功 false:無効なデータ。失敗時は現在値を保持する</returns>
	bool Load(const std::filesystem::path &path, std::string &error);

	/// <summary>
	/// JSON文字列を検証し、全設定の読み込み成功後だけ現在値を置き換える
	/// </summary>
	/// <param name="text">ファイル操作を行わず読み込む起動設定</param>
	/// <param name="error">失敗理由。成功時は空</param>
	/// <returns>true:成功 false:無効なデータ。失敗時は以前の設定を保持する</returns>
	bool Deserialize(std::string_view text, std::string &error);
};
