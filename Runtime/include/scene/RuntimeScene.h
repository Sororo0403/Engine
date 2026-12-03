#pragma once

#include "gameplay/GameActionReader.h"
#include "gameplay/GameConfig.h"
#include "gameplay/GameScriptSave.h"
#include "gameplay/SceneSimulation.h"
#include "scene/IScene.h"
#include "scene/ScenePresentation.h"
#include <optional>

struct EngineContext;
class InputSystem;
class RenderSystem;

/// <summary>
/// 出力されたシーンをEditorなしで更新・描画する
/// </summary>
class RuntimeScene final : public IScene {
  public:
	/// <summary>
	/// 共通機能と起動設定を保持する
	/// </summary>
	/// <param name="context">初期化済みの共通機能</param>
	/// <param name="config">検証済みのゲーム起動設定</param>
	/// <param name="saveLocation">通常または試遊用の保存先。指定がなければ今回の実行内だけで保持する</param>
	RuntimeScene(const EngineContext &context, GameConfig config,
	             std::optional<GameScriptSaveLocation> saveLocation);

	/// <summary>
	/// 出力されたシーンを読み込み、実行と描画を初期化する
	/// </summary>
	/// <returns>true:成功 false:ファイル・設定・描画の初期化失敗</returns>
	bool Initialize() override;

	/// <summary>
	/// アクティブ時に共通入力とゲーム時間を反映し、描画を更新する
	/// </summary>
	/// <param name="deltaTime">経過秒数</param>
	/// <returns>true:成功 false:実行または描画更新失敗</returns>
	bool Update(float deltaTime) override;

	/// <summary>
	/// バックバッファへゲームを描画する
	/// </summary>
	void Draw() const override;

	/// <summary>
	/// ゲームからの終了要求を確認する
	/// </summary>
	/// <returns>true:終了する false:継続する</returns>
	bool IsCloseApproved() const override;
	void Finalize() override {}
	bool RequestClose() override { return true; }
	std::string GetWindowTitle() const override { return {}; }

  private:
	bool AdvanceGame(float seconds, bool inputActive, SceneObjectId &invalidObject);
	bool UpdateAudio(bool suspended, ScenePresentation::AudioUpdate update,
	                 std::string &error, SceneObjectId &invalidObject);

	const InputSystem &input_;
	RenderSystem &render_;
	GameConfig config_;
	std::optional<GameScriptSaveLocation> saveLocation_;
	GameActionReader actionReader_;
	SceneSimulation simulation_;
	SceneRenderer renderer_;
	SceneAudioPlayer audioPlayer_;
	GameScriptSave scriptSave_;
};
