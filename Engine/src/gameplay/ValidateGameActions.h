#pragma once

#include "gameplay/GameActionBinding.h"
#include <algorithm>

namespace GameActionDetail {
template <class Action, class Validate>
bool ValidateActions(std::span<const Action> actions, Validate validate) {
	if (actions.size() > GameActionBinding::kMaximumCount)
		return false;
	for (std::size_t index = 0; index < actions.size(); ++index) {
		const auto &action = actions[index];
		if (!GameActionBinding::IsValidName(action.name) || !validate(action))
			return false;
		const auto previous = actions.first(index);
		if (std::ranges::find(previous, action.name, &Action::name) != previous.end())
			return false;
	}
	return true;
}
}
