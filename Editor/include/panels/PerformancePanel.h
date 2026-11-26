#pragma once

#include "diagnostics/FrameTimingHistory.h"

class ImGuiSystem;

/// <summary>
/// フレーム間隔の推移とシーンの描画サイズを表示する
/// </summary>
class PerformancePanel {
  public:
	/// <summary>
	/// パネルを開き、次の描画時にフォーカスを移す
	/// </summary>
	void Show();

	/// <summary>
	/// パネルと計測状態を初期化する。最初の更新は計測の準備に使用する
	/// </summary>
	void Reset();

	/// <summary>
	/// 一時停止中を除きフレーム間隔を記録する。パネルを閉じている間も記録する
	/// </summary>
	/// <param name="deltaTime">前フレームからの経過時間（秒）</param>
	void Record(float deltaTime);

	/// <summary>
	/// パネルが開いている場合にフレーム間隔の計測値を表示する
	/// </summary>
	/// <param name="ui">フレーム開始済みのUI</param>
	void Draw(const ImGuiSystem &ui);

  private:
	FrameTimingHistory timing_;
	bool open_ = false;
	bool focusRequested_ = false;
	bool firstUpdate_ = true;

	static constexpr double kMaximumGraphMilliseconds = 250.0;
	static constexpr double kMinimumGraphMilliseconds = 1000.0 / 30.0;
	static constexpr float kGraphHeight = 100.0f;
};
