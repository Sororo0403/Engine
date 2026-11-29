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

std::span<const GameActionState>
GameActionReader::Read(std::span<const GameActionBinding> bindings,
                       const Keyboard &keyboard, const Mouse *mouse,
                       const Gamepad *gamepad, bool enabled,
                       const GameInputBindings &input) {
	const float pressThreshold = input.axisPressThreshold;
	const float releaseThreshold = input.axisReleaseThreshold;
	if (!SyncBindings(bindings)) {
		return {};
	}

	const bool mouseAllowed = enabled && mouse && mouse->IsConnected();
	const bool padConnected = enabled && gamepad && gamepad->IsConnected();
	constexpr std::size_t axisIndex = 3;
	struct DeviceSample {
		bool allowed;
		bool down;
		float value;
	};
	const auto button = [](bool allowed, bool down) {
		return DeviceSample{allowed, down, down ? 1.f : 0.f};
	};

	for (std::size_t index = 0; index < history_.size(); ++index) {
		auto &h = history_[index];
		auto &state = states_[index];
		const auto &binding = h.binding;

		if (!enabled) {
			h.devices.fill(DeviceHistory{});
			h.down = false;
			state.down = state.pressed = state.released = false;
			state.value = 0.f;
			continue;
		}

		// 押下と解放で閾値を分け、復帰時も解放側の閾値まで戻るのを待つ。
		float strength = 0.f;
		bool axisDown = false;
		if (padConnected && binding.gamepadAxis) {
			strength = AxisValue(*binding.gamepadAxis, gamepad->GetState());
			axisDown = (h.devices[axisIndex].held || h.devices[axisIndex].blocked)
			               ? strength > releaseThreshold
			               : strength >= pressThreshold;
		}
		const std::array samples{
		    button(true, binding.keyboard && keyboard.IsDown(*binding.keyboard)),
		    button(mouseAllowed, mouseAllowed && binding.mouse && mouse->IsDown(*binding.mouse)),
		    button(padConnected, padConnected && binding.gamepad && gamepad->IsDown(*binding.gamepad)),
		    DeviceSample{padConnected, axisDown, (std::max)(0.f, strength)}};
		bool down = false;
		bool cancelled = false;
		float value = 0.f;

		for (std::size_t i = 0; i < samples.size(); ++i) {
			auto &device = h.devices[i];
			const auto &sample = samples[i];
			if (!sample.allowed) {
				device.blocked = true;
				cancelled = cancelled || device.held;
			} else if (!sample.down) {
				device.blocked = false;
			}

			device.held = sample.allowed && sample.down && !device.blocked;
			down = down || device.held;

			if (sample.allowed && !device.blocked)
				value = (std::max)(value, sample.value);
		}

		state.down = down;
		state.pressed = down && !h.down;
		state.released = !down && h.down && !cancelled;
		state.value = value;
		h.down = down;
	}

	return states_;
}

bool GameActionReader::SyncBindings(std::span<const GameActionBinding> bindings) {
	if (!std::ranges::equal(history_, bindings, {}, &History::binding)) {
		if (!GameActionBinding::IsValid(bindings)) {
			Reset();
			return false;
		}

		std::vector<History> next;
		std::vector<GameActionState> nextStates;
		next.reserve(bindings.size());
		nextStates.reserve(bindings.size());
		for (const auto &binding : bindings) {
			const auto previous = std::ranges::find(history_, binding, &History::binding);
			next.push_back(previous == history_.end() ? History{binding} : *previous);
			nextStates.push_back({binding.name});
		}
		history_.swap(next);
		states_.swap(nextStates);
	}
	return true;
}

void GameActionReader::Reset() {
	history_.clear();
	states_.clear();
}
