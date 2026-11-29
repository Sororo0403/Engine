#include "gameplay/GameActionBinding.h"
#include "ValidateGameActions.h"
#include "platform/windows/StringConversion.h"
#include <algorithm>

bool GameActionBinding::UsesKey(std::span<const GameActionBinding> bindings,
                                Key key) {
	return std::ranges::any_of(bindings, [key](const auto &binding) {
		return binding.keyboard == key;
	});
}

bool GameActionBinding::IsValidName(std::string_view name) {
	return !name.empty() && name.size() <= kMaximumNameBytes &&
	       name.find('\0') == std::string_view::npos &&
	       !StringConversion::Utf8ToWide(std::string(name)).empty();
}

bool GameActionBinding::IsValid(std::span<const GameActionBinding> bindings) {
	return GameActionDetail::ValidateActions(bindings, [](const GameActionBinding &binding) {
		return (!binding.keyboard || !GetKeyName(*binding.keyboard).empty()) &&
		       (!binding.mouse || static_cast<std::size_t>(*binding.mouse) < kMouseOptions.size()) &&
		       (!binding.gamepad || static_cast<std::size_t>(*binding.gamepad) < kGamepadOptions.size()) &&
		       (!binding.gamepadAxis ||
		        static_cast<std::size_t>(*binding.gamepadAxis) < kGamepadAxisOptions.size());
	});
}
