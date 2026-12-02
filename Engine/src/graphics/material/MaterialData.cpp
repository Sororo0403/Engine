#include "graphics/material/MaterialData.h"
#include "math/MathUtils.h"
#include <algorithm>
#include <initializer_list>

bool MaterialData::IsValid() const {
	const auto channels = {baseColor.x, baseColor.y, baseColor.z, baseColor.w};
	return std::ranges::all_of(channels, [](float value) {
		       return value >= 0.0f && value <= 1.0f;
	       }) &&
	       MathUtils::IsFinite(uvScale) && MathUtils::IsFinite(uvOffset) &&
	       (shadingMode == ShadingMode::LIT ||
	        shadingMode == ShadingMode::UNLIT);
}

bool MaterialData::operator==(const MaterialData &other) const {
	return baseColor.x == other.baseColor.x &&
	       baseColor.y == other.baseColor.y &&
	       baseColor.z == other.baseColor.z &&
	       baseColor.w == other.baseColor.w && uvScale.x == other.uvScale.x &&
	       uvScale.y == other.uvScale.y && uvOffset.x == other.uvOffset.x &&
	       uvOffset.y == other.uvOffset.y && shadingMode == other.shadingMode &&
	       receiveFog == other.receiveFog;
}
