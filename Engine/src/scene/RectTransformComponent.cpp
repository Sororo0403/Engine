#include "scene/RectTransformComponent.h"
#include <cmath>

bool RectTransformComponent::IsValid() const {
	if (!(std::abs(rotationDegrees) <= 36000))
		return false;

	for (std::size_t i = 0; i < 2; ++i) {
		if (!(anchorMin[i] >= 0 && anchorMin[i] <= anchorMax[i] &&
		      anchorMax[i] <= 1 && pivot[i] >= 0 && pivot[i] <= 1 &&
		      std::abs(position[i]) <= 100000 && std::abs(sizeDelta[i]) <= 100000))
			return false;
	}

	return true;
}
