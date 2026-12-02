#include "gameplay/GameActionReader.h"
#include "gameplay/GameInputBindings.h"
#include "input/Gamepad.h"
#include "input/Keyboard.h"
#include "input/Mouse.h"
#include <algorithm>
#include <optional>

namespace {
/// <summary>
/// 選んだトリガーやスティック方向の強さを取得する
/// </summary>
float AxisValue(GameActionBinding::GamepadAxis axis,
                const GamepadState &state) {
	using Axis = GameActionBinding::GamepadAxis;

	switch (axis) {
	case Axis::LEFT_TRIGGER:
		return state.leftTrigger;
	case Axis::RIGHT_TRIGGER:
		return state.rightTrigger;
	case Axis::LEFT_UP:
		return state.leftStick.y;
	case Axis::LEFT_DOWN:
		return -state.leftStick.y;
	case Axis::LEFT_LEFT:
		return -state.leftStick.x;
	case Axis::LEFT_RIGHT:
		return state.leftStick.x;
	case Axis::RIGHT_UP:
		return state.rightStick.y;
	case Axis::RIGHT_DOWN:
		return -state.rightStick.y;
	case Axis::RIGHT_LEFT:
		return -state.rightStick.x;
	case Axis::RIGHT_RIGHT:
		return state.rightStick.x;
	}

	return 0;
}
std::optional<float> ReadAxisStrength(const Gamepad *gamepad,
                                      const GameActionBinding &binding) {
	if (gamepad && binding.gamepadAxis)
		return AxisValue(*binding.gamepadAxis, gamepad->GetState());
	return std::nullopt;
}

bool AxisIsDown(bool waitingForRelease, float strength, const GameInputBindings &input) {
	// Keep the release threshold active until the axis returns to neutral.
	return waitingForRelease ? strength > input.axisReleaseThreshold
	                         : strength >= input.axisPressThreshold;
}
} // namespace

bool GameActionReader::DeviceHistory::Update(bool allowed, bool physicalDown) {
	if (!allowed) {
		const bool cancelled = held;
		held = false;
		blocked = true;
		return cancelled;
	}

	if (!physicalDown)
		blocked = false;
	held = physicalDown && !blocked;
	return false;
}

std::span<const GameActionState>
GameActionReader::Read(std::span<const GameActionBinding> bindings,
                       const Keyboard &keyboard, const Mouse *mouse,
                       const Gamepad *gamepad, bool enabled,
                       const GameInputBindings &input) {
	if (!SyncBindings(bindings)) {
		return {};
	}

	if (!enabled) {
		// 操作名を残し、前回の押下履歴と今回の取得結果を同時にクリアする。
		for (std::size_t index = 0; index < history_.size(); ++index) {
			auto &history = history_[index];
			auto &state = states_[index];
			history.presses = {};
			state.down = state.pressed = state.released = false;
			state.value = 0.f;
		}
		return states_;
	}

	const bool mouseAllowed = mouse && mouse->IsConnected();
	const bool padConnected = gamepad && gamepad->IsConnected();

	for (std::size_t index = 0; index < history_.size(); ++index) {
		ReadAction(history_[index], states_[index], keyboard,
		           mouseAllowed ? mouse : nullptr,
		           padConnected ? gamepad : nullptr, input);
	}

	return states_;
}

void GameActionReader::ReadAction(History &history, GameActionState &state,
                                  const Keyboard &keyboard, const Mouse *mouse,
                                  const Gamepad *gamepad, const GameInputBindings &input) {
	const auto &binding = history.binding;
	auto &presses = history.presses;

	bool down = false;
	float value = 0.f;
	bool releaseSuppressed = false;

	const auto sample = [&](DeviceHistory &device, bool allowed, bool physicalDown, float strength) {
		// 切断や入力無効化で押下が途切れても、解放イベントは出さない。
		releaseSuppressed |= device.Update(allowed, physicalDown);
		down |= device.held;

		if (allowed && !device.blocked)
			value = (std::max)(value, strength);
	};
	const auto sampleButton = [&](DeviceHistory &device, bool allowed, bool physicalDown) {
		sample(device, allowed, physicalDown, physicalDown ? 1.f : 0.f);
	};
	sampleButton(presses.keyboard, true, binding.keyboard && keyboard.IsDown(*binding.keyboard));
	sampleButton(presses.mouse, mouse != nullptr,
	             mouse && binding.mouse && mouse->IsDown(*binding.mouse));
	sampleButton(presses.button, gamepad != nullptr,
	             gamepad && binding.gamepad && gamepad->IsDown(*binding.gamepad));

	const auto axisStrength = ReadAxisStrength(gamepad, binding);
	sample(presses.axis, gamepad != nullptr,
	       axisStrength && AxisIsDown(presses.axis.held || presses.axis.blocked, *axisStrength, input),
	       (std::max)(0.f, axisStrength.value_or(0.f)));

	state.pressed = down && !presses.wasDown;
	state.released = !down && presses.wasDown && !releaseSuppressed;
	state.down = down;
	state.value = value;
	presses.wasDown = down;
}

bool GameActionReader::SyncBindings(std::span<const GameActionBinding> bindings) {
	if (std::ranges::equal(history_, bindings, {}, &History::binding)) {
		return true;
	}
	if (!GameActionBinding::IsValid(bindings)) {
		Reset();
		return false;
	}

	std::vector<History> nextHistory;
	std::vector<GameActionState> nextStates;
	nextHistory.reserve(bindings.size());
	nextStates.reserve(bindings.size());
	for (const auto &binding : bindings) {
		// 順番だけ変わった操作も、割り当てが同じなら押下履歴を引き継ぐ。
		const auto previous = std::ranges::find(history_, binding, &History::binding);
		nextHistory.push_back({binding, previous == history_.end() ? PressHistory{} : previous->presses});
		nextStates.push_back({binding.name});
	}
	history_.swap(nextHistory);
	states_.swap(nextStates);
	return true;
}

void GameActionReader::Reset() {
	history_.clear();
	states_.clear();
}
