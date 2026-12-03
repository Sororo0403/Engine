#pragma once

#include "core/LogEntry.h"
#include "export/GameExporter.h"
#include "platform/windows/ShellUtils.h"
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class ImGuiSystem;
struct GameConfig;

enum class GameExportResultAction {
	NONE, CLOSE, OPEN_SOURCE_SCENE
};

/// <summary>
/// ゲーム出力の完了後に、出力フォルダ・単独起動・起動ログの確認を表示する
/// </summary>
class GameExportResultDialog {
  public:
	/// <summary>
	/// 成功した出力先を保持し、完了画面の表示を予約する
	/// </summary>
	/// <param name="directory">出力済みパッケージの絶対パス</param>
	/// <param name="projectRoot">編集元プロジェクト</param>
	/// <param name="sources">配布先と編集元のシーンの対応</param>
	/// <param name="package">配布パッケージの識別子と対応機能</param>
	void Show(std::filesystem::path directory,
	          const std::filesystem::path &projectRoot,
	          std::vector<GameExporter::SceneSource> sources,
	          GameExporter::PackageMetadata package);

	/// <summary>
	/// 素材の移動後に、元のシーンを開くためのパスを更新する
	/// </summary>
	void OnAssetsMoved(std::span<const std::pair<std::filesystem::path,
	                                            std::filesystem::path>> moves);

	/// <summary>
	/// 現在の配布版とログの表示位置を保持したまま結果画面に戻る
	/// </summary>
	void Reopen() { opening_ = true; }

	/// <summary>
	/// 元の配布結果へ戻り、編集用シーンを開けなかった理由を表示する
	/// </summary>
	void ReopenWithError(std::string error) {
		error_ = std::move(error);
		Reopen();
	}

	/// <summary>
	/// 開くよう要求された編集元シーンを取得する
	/// </summary>
	const std::filesystem::path &GetRequestedSourceScene() const { return requestedSourceScene_; }
	SceneObjectId GetRequestedSourceObject() const { return requestedSourceObject_; }

	/// <summary>
	/// 出力先を表示し、開く・起動・閉じる操作を受け付ける。失敗時は画面を保持する
	/// </summary>
	/// <param name="ui">フレーム開始済みのUI</param>
	/// <param name="projectRoot">現在のプロジェクト。プロジェクト未選択時は空</param>
	/// <returns>閉じる、元シーンを開く、または要求なし</returns>
	GameExportResultAction Draw(const ImGuiSystem &ui,
	                            const std::filesystem::path &projectRoot);

  private:
	struct GameRun {
		ShellUtils::ExecutableProcess process;
		std::string status;
		SceneObjectId failedSourceObject = 0;
		std::filesystem::path startupScenePath;
		std::filesystem::path launchFailurePath;
		std::filesystem::path destinationFailurePath;
		std::filesystem::path runningSceneFailurePath;
		std::filesystem::path testSavePath;
		std::filesystem::path sourceProjectRoot;
		std::vector<GameExporter::SceneSource> sceneSources;
		std::string sourcePackageId;
		std::string launchedPackageId;
		std::optional<std::uintmax_t> logStart;
		std::optional<std::uintmax_t> logErrorOffset;
		bool showLog = false;
		LogLevel minimumLogLevel = LogLevel::LOG_INFO;
		bool launchFailed = false;
	};

	/// <summary>
	/// ゲームを起動し、今回のログの開始位置を記録する。ログを更新した場合はtrue
	/// </summary>
	static void SetLaunchLogOffset(GameRun &run, std::uintmax_t size,
	                               const std::error_code &status);
	bool CheckTestSaveAvailable(const std::filesystem::path &testSavePath);
	bool StartGame(bool freshStart = false);

	/// <summary>
	/// 配布版の画面設定と起動シーンを読み直し、表示内容と読み込みエラーを更新する
	/// </summary>
	void ReloadGameSettings(GameConfig &config, bool supportsFreshStart);

	/// <summary>
	/// 出力したゲームのログを異常終了の原因行または末尾から読み直し、表示本文が変わった場合はtrueを返す
	/// </summary>
	bool RefreshLog();
	bool UpdateLogText(std::string text);

	/// <summary>
	/// 異常終了した実行のログを原因の行から表示する
	/// </summary>
	bool OpenLogAtCrashCause();

	/// <summary>
	/// 起動したゲームの終了を確認する。異常終了した場合はログを開く
	/// </summary>
	void ReadCrashLocation(GameRun &run);
	bool UpdateGameProcess(bool &jumpToBeginning, bool &jumpToLatest);

	std::filesystem::path directory_;
	std::filesystem::path requestedSourceScene_;
	SceneObjectId requestedSourceObject_ = 0;
	const std::filesystem::path &DrawRunStatus(const ImGuiSystem &ui, const GameRun &run) const;
	void DrawSourceSceneButton(const ImGuiSystem &ui, const GameRun &run,
	                           const std::filesystem::path &sourcePath);
	void DrawOpenSourceScene(const ImGuiSystem &ui, const GameRun &run,
	                         const std::filesystem::path &projectRoot,
	                         const std::filesystem::path &failedRuntimeScene);
	void DrawRunButtons(const ImGuiSystem &ui, const GameRun &run, bool &jumpToLatest);
	void DrawGameLog(const ImGuiSystem &ui, GameRun &run, bool jumpToBeginning,
	                 bool jumpToLatest, bool refreshedLog);
	void DrawLogContents(const ImGuiSystem &ui, const GameRun &run,
	                     const std::string &displayedLog, bool jumpToBeginning,
	                     bool jumpToLatest, bool changedLevel, bool refreshedLog);

	std::map<std::filesystem::path, GameRun> runs_;
	std::string error_;
	std::string packageSettingsError_;
	bool supportsFreshStart_ = false;
	std::string log_, logError_;
	std::string filteredLog_;
	std::optional<LogLevel> filteredLogLevel_;
	std::chrono::steady_clock::time_point nextLogRefresh_;
	bool opening_ = false;
	bool logTruncated_ = false;
};
