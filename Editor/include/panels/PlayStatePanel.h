#pragma once

#include "scene/SceneObjectId.h"
#include <filesystem>

class ImGuiSystem;
class EditorPlaySession;

/// <summary>
/// 再生中のシーン、入力対象キャラクター、描画カメラ、共有スクリプトデータを表示する
/// </summary>
class PlayStatePanel {
  public:
	/// <summary>
	/// パネルを開き、次の描画時にフォーカスを移す
	/// </summary>
	void Show();

	/// <summary>
	/// パネルを閉じ、表示要求を初期化する
	/// </summary>
	void Reset();

	/// <summary>
	/// 開いている場合だけ、今回の更新で確定した再生状態を表示する
	/// </summary>
	/// <param name="ui">フレーム開始済みのUI</param>
	/// <param name="session">参照する再生セッション。シーンと時間制御は変更しない</param>
	/// <param name="initialScenePath">Play開始時のシーン。未保存なら空</param>
	/// <returns>選択先のID。操作なし・停止中はIDが0</returns>
	SceneObjectId Draw(const ImGuiSystem &ui, const EditorPlaySession &session,
	             const std::filesystem::path &initialScenePath);

  private:
	bool open_ = false;
	bool focusRequested_ = false;
};
