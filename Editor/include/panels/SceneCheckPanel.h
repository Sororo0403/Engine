#pragma once

#include "gameplay/SceneValidation.h"
#include "gameplay/GameActionBinding.h"
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>
class ImGuiSystem;
class Scene;
struct SceneObject;

/// <summary>
/// 編集シーンの再生設定とアセット参照を手動検証し、結果と対象物体への選択・フレーム要求を表示する
/// </summary>
class SceneCheckPanel {
  public:
	/// <summary>
	/// 描画後に実行する、問題のある物体や素材を表示する要求
	/// </summary>
	struct Request {
		SceneObjectId objectId = 0;
		std::filesystem::path scriptPath;
		std::string scriptDiagnostic;
		std::filesystem::path scenePath;
		SceneObjectId destinationObjectId = 0;
		std::filesystem::path reloadPath;
	};

	/// <summary>
	/// パネルを開き、次の描画で現在のシーンを検証する
	/// </summary>
	void Show();

	/// <summary>
	/// パネルが開いていれば、フォーカスを移さずに再検査を予約する
	/// </summary>
	void RequestRecheckIfOpen();

	/// <summary>
	/// 検証結果とパネルの表示状態をクリアする
	/// </summary>
	void Reset();

	/// <summary>
	/// 別のシーンを開いたら前の結果と検索語を破棄する。パネルが開いていれば再検査を予約する
	/// </summary>
	/// <param name="previous">切り替え前のシーン。未保存なら空</param>
	/// <param name="current">開いたシーンのパス</param>
	void OnSceneOpened(const std::filesystem::path &previous,
	                   const std::filesystem::path &current);

	/// <summary>
	/// 表示中の検索語と参照を移動先に合わせ、再検査する
	/// </summary>
	void OnAssetsMoved(
	    std::span<const std::pair<std::filesystem::path, std::filesystem::path>> moves);

	/// <summary>
	/// 最後の検証結果を検索して表示する
	/// </summary>
	/// <param name="ui">フレーム開始済みのUI</param>
	/// <param name="scene">検証対象と選択先を確認する編集シーン</param>
	/// <param name="fallback">現在のSceneカメラ姿勢</param>
	/// <param name="bindings">現在のゲーム設定にある名前付き操作</param>
	/// <param name="editStateId">現在の確定済み編集状態の識別子</param>
	/// <returns>物体の選択、スクリプトや参照シーンを開く操作、素材の再読み込みの要求</returns>
	Request Draw(const ImGuiSystem &ui, const Scene &scene,
	             const CameraPose &fallback,
	             std::span<const GameActionBinding> bindings,
	             std::uint64_t editStateId);

  private:
	void DrawCheckButton(const ImGuiSystem &ui, const Scene &scene,
	                     const CameraPose &fallback,
	                     std::span<const GameActionBinding> bindings,
	                     std::uint64_t editStateId);
	Request DrawIssues(const ImGuiSystem &ui, const Scene &scene);
	void DrawIssueRow(const ImGuiSystem &ui, const Scene &scene,
	                  std::size_t i, Request &requested);
	void DrawAssetActions(const ImGuiSystem &ui, const SceneObject *object,
	                      std::size_t i, Request &requested);
	void DrawReloadAction(const ImGuiSystem &ui, const SceneObject &object,
	                      std::size_t i, bool fileExists, Request &requested);

	/// <summary>
	/// 現在の編集シーンの再生設定と素材参照を検証し、結果を置き換える
	/// </summary>
	void Check(const Scene &scene, const CameraPose &fallback,
	           std::span<const GameActionBinding> bindings);

	/// <summary>
	/// メッセージ・素材パス・現在の物体名・IDのいずれかが検索文字列を含むか調べる
	/// </summary>
	/// <param name="issue">最後の検証結果</param>
	/// <param name="scene">現在の物体名を確認するシーン</param>
	/// <returns>true:部分一致、または検索が空 false:一致しない。英字の大文字と小文字は区別する</returns>
	bool MatchesFilter(const SceneValidationIssue &issue,
	                   const Scene &scene,
	                   const std::filesystem::path &searchPath) const;

	std::vector<SceneValidationIssue> issues_;
	std::vector<GameActionBinding> checkedBindings_;
	std::uint64_t checkedEditStateId_ = 0;
	std::optional<std::size_t> lastIssue_;
	std::optional<std::size_t> scrollToIssue_;
	std::string error_;
	std::string assetActionError_;
	std::string filter_;
	bool open_ = false;
	bool checkRequested_ = false;
	bool focusRequested_ = false;
	bool checked_ = false;
};
