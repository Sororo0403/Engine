#pragma once

#include "gameplay/GameActionState.h"
#include <vector>

class Keyboard;
class Mouse;
class Gamepad;
struct GameInputBindings;

/// <summary>
/// Editorと出力ゲームで共通の名前付き操作を取得し、機器を合成した押下・解放を保持する
/// </summary>
class GameActionReader {
  public:
	/// <summary>
	/// 機器ごとの入力許可を反映して取得する。開始・再接続・許可復帰時は一度離すまで反映しない
	/// </summary>
	/// <param name="bindings">検証済みの設定。変更した操作だけ履歴を初期化する</param>
	/// <param name="keyboard">今回のキー状態</param>
	/// <param name="mouse">今回のマウス状態。nullは無効</param>
	/// <param name="gamepad">今回のゲームパッド状態。nullは無効</param>
	/// <param name="enabled">ゲーム操作を許可する。falseでは全状態を解除する</param>
	/// <param name="input">軸入力の押下・解放しきい値を保持する設定</param>
	/// <returns>次のRead・Resetまで有効な一覧。無効な設定は空。入力禁止中も操作名は保持する</returns>
	std::span<const GameActionState>
	Read(std::span<const GameActionBinding> bindings, const Keyboard &keyboard,
	     const Mouse *mouse, const Gamepad *gamepad, bool enabled,
	     const GameInputBindings &input);

	/// <summary>
	/// 操作の履歴を解放し、次の取得を開始直後として扱う
	/// </summary>
	void Reset();

  private:
	bool SyncBindings(std::span<const GameActionBinding> bindings);

	struct DeviceHistory {
		// 押下中だった機器が無効になり、操作を取り消したときだけtrueを返す。
		bool Update(bool allowed, bool physicalDown);

		bool blocked = true;
		bool held = false;
	};

	struct PressHistory {
		DeviceHistory keyboard, mouse, button, axis;
		bool wasDown = false;
	};

	struct History {
		GameActionBinding binding;
		PressHistory presses{};
	};

	static void ReadAction(History &history, GameActionState &state,
	                       const Keyboard &keyboard, const Mouse *mouse,
	                       const Gamepad *gamepad, const GameInputBindings &input);

	std::vector<History> history_;
	std::vector<GameActionState> states_;
};
