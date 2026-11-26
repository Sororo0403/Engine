#include "ui/UIInput.h"
#include <cmath>

bool UIInput::IsValidSize(int width, int height) {
	constexpr int maximumDimension = 16384;
	return width >= 1 && width <= maximumDimension &&
	       height >= 1 && height <= maximumDimension;
}

bool UIInput::IsValid() const {
	return IsValidSize(width, height) &&
	       horizontal >= -1 && horizontal <= 1 && vertical >= -1 &&
	       vertical <= 1 && focusStep >= -1 && focusStep <= 1 &&
	       (!pointerValid ||
	        (std::isfinite(pointerX) && std::isfinite(pointerY) &&
	         pointerX >= 0 && pointerX <= 1 && pointerY >= 0 && pointerY <= 1));
}
