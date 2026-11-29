#include "gameplay/GameActionReader.h"
#include "gameplay/GameInputBindings.h"
#include "input/Gamepad.h"
#include "input/Keyboard.h"
#include "input/Mouse.h"
#include <algorithm>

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
		for (auto &history : history_) {
			history.devices = {};
			history.down = false;
		}
		for (auto &state : states_) {
			state.down = state.pressed = state.released = false;
			state.value = 0.f;
		}
		return states_;
	}

	const float pressThreshold = input.axisPressThreshold;
	const float releaseThreshold = input.axisReleaseThreshold;
	const bool mouseAllowed = mouse && mouse->IsConnected();
	const bool padConnected = gamepad && gamepad->IsConnected();

	for (std::size_t index = 0; index < history_.size(); ++index) {
		auto &history = history_[index];
		auto &state = states_[index];
		const auto &binding = history.binding;

		state.down = false;
		state.value = 0.f;
		bool releaseSuppressed = false;

		const auto sample = [&](DeviceHistory &device, bool allowed, bool held, float strength) {
			// 切断や入力無効化で押下が途切れても、解放イベントは出さない。
			releaseSuppressed |= device.Update(allowed, held);
			state.down |= device.held;

			if (allowed && !device.blocked)
				state.value = (std::max)(state.value, strength);
		};
		const auto sampleButton = [&](DeviceHistory &device, bool allowed, bool held) {
			sample(device, allowed, held, held ? 1.f : 0.f);
		};
		sampleButton(history.devices.keyboard, true, binding.keyboard && keyboard.IsDown(*binding.keyboard));
		sampleButton(history.devices.mouse, mouseAllowed,
		             mouseAllowed && binding.mouse && mouse->IsDown(*binding.mouse));
		sampleButton(history.devices.button, padConnected,
		             padConnected && binding.gamepad && gamepad->IsDown(*binding.gamepad));

		// 押下中も入力復帰時も、解放閾値まで戻るのを待つ。
		auto &axis = history.devices.axis;
		const bool axisAssigned = padConnected && binding.gamepadAxis.has_value();
		const float axisStrength = axisAssigned
		                               ? AxisValue(*binding.gamepadAxis, gamepad->GetState())
		                               : 0.f;
		const bool waitForRelease = axis.held || axis.blocked;
		const bool axisDown = axisAssigned && (waitForRelease ? axisStrength > releaseThreshold
		                                                       : axisStrength >= pressThreshold);
		sample(axis, padConnected, axisDown, (std::max)(0.f, axisStrength));

		state.pressed = state.down && !history.down;
		state.released = !state.down && history.down && !releaseSuppressed;
		history.down = state.down;
	}

	return states_;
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
		nextHistory.push_back(previous == history_.end() ? History{binding} : *previous);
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
