#include "scene/SceneGrid.h"

#include "graphics/render/DebugLine.h"
#include "scene/SceneRenderer.h"

#include <algorithm>
#include <cmath>

namespace {

struct GridBounds {
	double minX, maxX, minZ, maxZ;
};

GridBounds GetGridBounds(const DirectX::XMFLOAT4X4 &view,
                         const DirectX::XMFLOAT4X4 &projection,
                         const DirectX::XMFLOAT3 &cameraPosition, float farClip) {
	// Bound the view frustum by its camera origin and far-plane corners.
	const double halfWidth = static_cast<double>(farClip) / projection._11;
	const double halfHeight = static_cast<double>(farClip) / projection._22;
	const double farX = static_cast<double>(farClip) * view._13;
	const double farZ = static_cast<double>(farClip) * view._33;
	const double spanX = halfWidth * std::abs(view._11) + halfHeight * std::abs(view._12);
	const double spanZ = halfWidth * std::abs(view._31) + halfHeight * std::abs(view._32);
	const double minX = cameraPosition.x + std::min(0.0, farX - spanX);
	const double maxX = cameraPosition.x + std::max(0.0, farX + spanX);
	const double minZ = cameraPosition.z + std::min(0.0, farZ - spanZ);
	const double maxZ = cameraPosition.z + std::max(0.0, farZ + spanZ);
	return {minX, maxX, minZ, maxZ};
}

bool DrawAxisIfVisible(SceneRenderer &renderer, double minimum, double maximum,
                       const DebugLine &axis) {
	return minimum > 0.0 || maximum < 0.0 || renderer.AddDebugLine(axis);
}

} // namespace

bool SceneGrid::Settings::IsValid() const {
	return std::isfinite(height) && std::abs(height) <= kMaximumHeight &&
	       std::isfinite(spacing) && spacing > 0.0f && spacing <= kMaximumSpacing;
}

bool SceneGrid::SetSettings(const Settings &settings) {
	if (!settings.IsValid()) {
		return false;
	}

	settings_ = settings;
	return true;
}

SceneGrid::Settings SceneGrid::GetSettings() const {
	return settings_;
}

bool SceneGrid::Update(SceneRenderer &renderer,
                       const DirectX::XMFLOAT3 &cameraPosition, float farClip) const {
	DirectX::XMFLOAT4X4 view, projection;
	if (!renderer.GetCameraMatrices(view, projection)) {
		return false;
	}

	const auto [minX, maxX, minZ, maxZ] =
	    GetGridBounds(view, projection, cameraPosition, farClip);

	// Increase spacing in major-line steps when the view covers too many cells.
	double spacing = settings_.spacing;
	const double width = std::max(maxX - minX, maxZ - minZ);
	while (width > spacing * (kMaximumLinesPerAxis - 2)) {
		spacing *= kMajorLineInterval;
	}

	const auto drawLines = [&](double minimum, double maximum, bool alongX) {
		const double first = std::ceil(minimum / spacing);
		const double last = std::floor(maximum / spacing);
		for (int line = 0; line < kMaximumLinesPerAxis && first + line <= last; ++line) {
			const double index = first + line;
			if (index == 0.0) {
				continue;
			}
			const auto &color = std::fmod(index, kMajorLineInterval) == 0.0
			                        ? majorColor_
			                        : minorColor_;
			const float offset = static_cast<float>(index * spacing);
			const DebugLine gridLine = alongX
			    ? DebugLine{{static_cast<float>(minX), settings_.height, offset},
			                {static_cast<float>(maxX), settings_.height, offset}, color}
			    : DebugLine{{offset, settings_.height, static_cast<float>(minZ)},
			                {offset, settings_.height, static_cast<float>(maxZ)}, color};
			if (!renderer.AddDebugLine(gridLine)) {
				return false;
			}
		}
		return true;
	};

	const DebugLine xAxis{{static_cast<float>(minX), settings_.height, 0.0f},
	                      {static_cast<float>(maxX), settings_.height, 0.0f}, xAxisColor_};
	const DebugLine zAxis{{0.0f, settings_.height, static_cast<float>(minZ)},
	                      {0.0f, settings_.height, static_cast<float>(maxZ)}, zAxisColor_};
	return drawLines(minZ, maxZ, true) && drawLines(minX, maxX, false) &&
	       DrawAxisIfVisible(renderer, minZ, maxZ, xAxis) &&
	       DrawAxisIfVisible(renderer, minX, maxX, zAxis);
}
