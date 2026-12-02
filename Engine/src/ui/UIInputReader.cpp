#include "ui/UIInputReader.h"
#include "input/Gamepad.h"
#include "input/Keyboard.h"
#include "input/Mouse.h"

namespace {
void ReadPointer(UIInput &result, const Mouse &mouse, std::optional<MouseButton> button) {
	const auto &state = mouse.GetState();
	result.pointerValid = state.connected && state.positionValid &&
	                      state.positionX >= 0 && state.positionY >= 0 &&
	                      state.positionX < result.width &&
	                      state.positionY < result.height;
	if (result.pointerValid) {
		result.pointerX =
		    static_cast<float>(state.positionX) / static_cast<float>(result.width);
		result.pointerY = static_cast<float>(state.positionY) /
		                  static_cast<float>(result.height);
	}

	result.pointerPressed = button && mouse.IsPressed(*button);
	result.pointerDown = button && mouse.IsDown(*button);
}

int ReadFocusStep(const Keyboard &keyboard, const GameInputBindings::UI &bindings) {
	if (!bindings.next || !keyboard.IsPressed(*bindings.next))
		return 0;
	constexpr std::array reverseKeys{Key::UNKNOWN, Key::SHIFT, Key::CTRL, Key::ALT};
	const auto modifier = static_cast<std::size_t>(bindings.reverseModifier);
	const bool reverse = modifier > 0 && modifier < reverseKeys.size() &&
	                     keyboard.IsDown(reverseKeys[modifier]);
	return reverse ? -1 : 1;
}

void ReadNavigation(UIInput &result, const Keyboard &keyboard,
                    const Gamepad *gamepad, const GameInputBindings::UI &bindings) {
	using UI = GameInputBindings::UI;
	const auto pressed = [&](UI::Action action) {
		const auto key = bindings.keys[action];
		const auto button = bindings.buttons[action];
		return (key && keyboard.IsPressed(*key)) ||
		       (gamepad && button && gamepad->IsPressed(*button));
	};
	result.focusStep = ReadFocusStep(keyboard, bindings);
	result.horizontal = int(pressed(UI::RIGHT)) - int(pressed(UI::LEFT));
	result.vertical = int(pressed(UI::DOWN)) - int(pressed(UI::UP));
	const auto primary = bindings.keys[UI::SUBMIT];
	const auto alternate = bindings.alternateSubmit;
	const auto button = bindings.buttons[UI::SUBMIT];
	result.submitPressed = pressed(UI::SUBMIT) || (alternate && keyboard.IsPressed(*alternate));
	result.submitDown = (primary && keyboard.IsDown(*primary)) ||
	                    (alternate && keyboard.IsDown(*alternate)) ||
	                    (gamepad && button && gamepad->IsDown(*button));
}
} // namespace

UIInput UIInputReader::Read(const Keyboard &keyboard, const Mouse *mouse,
                            const Gamepad *gamepad, int width, int height,
                            bool enabled, bool navigationEnabled,
                            const GameInputBindings::UI &bindings) {
	UIInput result;
	result.capturesGameplay = bindings.capturesGameplay;
	if (!UIInput::IsValidSize(width, height))
		return result;
	result.width = width;
	result.height = height;
	result.enabled = enabled;
	result.navigationEnabled = enabled && navigationEnabled;
	if (!enabled)
		return result;
	if (mouse) {
		ReadPointer(result, *mouse, bindings.pointer);
	}

	if (result.navigationEnabled) {
		ReadNavigation(result, keyboard, gamepad, bindings);
	}
	return result;
}
