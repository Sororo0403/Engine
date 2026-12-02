#pragma once

#include "gameplay/GameInputBindings.h"
#include "input/GamepadButton.h"
#include "input/MouseButton.h"
#include <algorithm>
#include <optional>
#include <span>
#include <string>

/// <summary>
/// 名前付き操作に割り当てるキー・ボタン・ゲームパッド軸。各入力は論理和で一つの操作として扱う
/// </summary>
struct GameActionBinding {
	static constexpr std::size_t kMaximumCount = 32;
	static constexpr std::size_t kMaximumNameBytes = 64;
	std::string name;
	std::optional<Key> keyboard;
	std::optional<MouseButton> mouse;
	std::optional<GamepadButton> gamepad;

	enum class GamepadAxis {
		LEFT_TRIGGER,
		RIGHT_TRIGGER,
		LEFT_UP,
		LEFT_DOWN,
		LEFT_LEFT,
		LEFT_RIGHT,
		RIGHT_UP,
		RIGHT_DOWN,
		RIGHT_LEFT,
		RIGHT_RIGHT
	};
	std::optional<GamepadAxis> gamepadAxis;


	static constexpr std::array<GameInputBindings::Option, 3>
	    kAdditionalKeyboardOptions{{{Key::ESCAPE, "Escape"}, {Key::ENTER, "Enter"}, {Key::TAB, "Tab"}}};

	template <class T> struct Option {
		T button;
		const char *name;
	};


	static constexpr std::array<Option<MouseButton>, 5> kMouseOptions{
	    {{MouseButton::LEFT, "Left"},
	     {MouseButton::RIGHT, "Right"},
	     {MouseButton::MIDDLE, "Middle"},
	     {MouseButton::BUTTON4, "Button4"},
	     {MouseButton::BUTTON5, "Button5"}}};
	static constexpr std::array<Option<GamepadButton>, 14> kGamepadOptions{
	    {{GamepadButton::SOUTH, "South"},
	     {GamepadButton::EAST, "East"},
	     {GamepadButton::WEST, "West"},
	     {GamepadButton::NORTH, "North"},
	     {GamepadButton::DPAD_UP, "DpadUp"},
	     {GamepadButton::DPAD_DOWN, "DpadDown"},
	     {GamepadButton::DPAD_LEFT, "DpadLeft"},
	     {GamepadButton::DPAD_RIGHT, "DpadRight"},
	     {GamepadButton::LEFT_SHOULDER, "LeftShoulder"},
	     {GamepadButton::RIGHT_SHOULDER, "RightShoulder"},
	     {GamepadButton::LEFT_STICK, "LeftStick"},
	     {GamepadButton::RIGHT_STICK, "RightStick"},
	     {GamepadButton::MENU, "Menu"},
	     {GamepadButton::VIEW, "View"}}};

	static constexpr std::array<Option<GamepadAxis>, 10> kGamepadAxisOptions{
	    {{GamepadAxis::LEFT_TRIGGER, "LeftTrigger"},
	     {GamepadAxis::RIGHT_TRIGGER, "RightTrigger"},
	     {GamepadAxis::LEFT_UP, "LeftStickUp"},
	     {GamepadAxis::LEFT_DOWN, "LeftStickDown"},
	     {GamepadAxis::LEFT_LEFT, "LeftStickLeft"},
	     {GamepadAxis::LEFT_RIGHT, "LeftStickRight"},
	     {GamepadAxis::RIGHT_UP, "RightStickUp"},
	     {GamepadAxis::RIGHT_DOWN, "RightStickDown"},
	     {GamepadAxis::RIGHT_LEFT, "RightStickLeft"},
	     {GamepadAxis::RIGHT_RIGHT, "RightStickRight"}}};

	/// <summary>
	/// 名前付き操作の設定に保存するキー名を取得する
	/// </summary>
	/// <param name="key">割り当てたキー</param>
	/// <returns>保存用の名前。未対応のキーは空</returns>
	static constexpr std::string_view GetKeyName(Key key) {
		const auto option = std::ranges::find(kAdditionalKeyboardOptions, key,
		                                      &GameInputBindings::Option::key);
		if (option != kAdditionalKeyboardOptions.end())
			return option->name;
		return GameInputBindings::GetName(key);
	}

	/// <summary>
	/// 名前付き操作の設定からキー名を読み取る
	/// </summary>
	/// <param name="name">設定に保存されたキー名</param>
	/// <returns>対応するキー。未対応の名前はnullopt</returns>
	static constexpr std::optional<Key> FromKeyName(std::string_view name) {
		const auto option = std::ranges::find(kAdditionalKeyboardOptions, name,
		                                      &GameInputBindings::Option::name);
		if (option != kAdditionalKeyboardOptions.end())
			return option->key;
		return GameInputBindings::FromName(name);
	}

	/// <summary>
	/// この操作にキー・ボタン・ゲームパッド軸のいずれかが割り当てられているか確認する
	/// </summary>
	bool HasAssignedInput() const {
		return keyboard || mouse || gamepad || gamepadAxis;
	}

	/// <summary>
	/// 指定のキーが名前付き操作に割り当て済みか確認する
	/// </summary>
	/// <param name="bindings">ゲーム全体の操作一覧</param>
	/// <param name="key">確認するキー</param>
	/// <returns>true:割り当てあり false:割り当てなし</returns>
	static bool UsesKey(std::span<const GameActionBinding> bindings, Key key);

	/// <summary>
	/// 操作名が空でなく、64バイト以内のNULを含まないUTF-8か確認する
	/// </summary>
	/// <param name="name">大文字・小文字を区別する操作名</param>
	/// <returns>true:有効 false:空・長すぎる・無効な文字列</returns>
	static bool IsValidName(std::string_view name);

	/// <summary>
	/// 件数・名前の重複・対応機器を確認する。未割り当ての操作も保存できる
	/// </summary>
	/// <param name="bindings">ゲーム全体の操作一覧</param>
	/// <returns>true:有効 false:件数・名前・機器が無効</returns>
	static bool IsValid(std::span<const GameActionBinding> bindings);

	/// <summary>
	/// 名前とすべての割り当てが一致するか確認する
	/// </summary>
	/// <param name="other">比較する操作</param>
	/// <returns>true:一致 false:不一致</returns>
	bool operator==(const GameActionBinding &other) const = default;
};
