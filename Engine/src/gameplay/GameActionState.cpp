#include "gameplay/GameActionState.h"
#include "ValidateGameActions.h"
#include <cmath>

bool GameActionState::IsValid(std::span<const GameActionState> states) {
	return GameActionDetail::ValidateActions(states, [](const GameActionState &state) {
		return (!state.pressed || state.down) && (!state.released || !state.down) &&
		       std::isfinite(state.value) && state.value >= 0 && state.value <= 1;
	});
}
