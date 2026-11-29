#include "assets/ScenePlacement.h"
#include "assets/ModelPlacement.h"
#include "camera/ObjectFrameBounds.h"
#include "graphics/model/ModelManager.h"
#include "math/MathUtils.h"
#include "math/TransformUtils.h"
#include "physics/ColliderUtils.h"
#include "scene/Scene.h"
#include "scene/SceneHierarchy.h"
#include "scene/SceneSerializer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace {
using Corners = std::array<DirectX::XMFLOAT3, 8>;

/// <summary>
/// 配置する形状の範囲を集める。カメラなどの原点は、形状がない組でだけ使用する
/// </summary>
bool VisitBounds(const Scene &scene, ModelManager &models, const auto &include) {
	bool hasBounds = false;

	for (const auto &[id, object] : scene.GetObjects()) {
		if (!TransformUtils::IsValid(object.transform)) {
			return false;
		}

		const bool renderable = object.IsRenderable();
		if (!object.collider && !renderable)
			continue;

		SceneWorldTransform world;
		if (!SceneHierarchy::GetWorldTransform(scene, id, world))
			return false;

		if (object.collider) {
			Corners corners;
			if (!ObjectFrameBounds::Get(object, world.matrix, corners, true) || !include(corners)) {
				return false;
			}
			hasBounds = true;
		}

		if (renderable) {
			const auto model = models.Load(object.mesh->modelPath);
			Corners corners;

			if (!model || !models.GetLocalBounds(model, corners)) {
				return false;
			}

			const auto matrix = DirectX::XMLoadFloat4x4(&world.matrix);

			for (auto &point : corners) {
				DirectX::XMStoreFloat3(
				    &point, DirectX::XMVector3TransformCoord(
				                DirectX::XMLoadFloat3(&point), matrix));
			}

			if (!include(corners))
				return false;
			hasBounds = true;
		}
	}

	if (hasBounds)
		return true;

	// 形状が一つもなければ、物体の原点を配置範囲に使う。
	for (const auto &[id, object] : scene.GetObjects()) {
		Corners corners;
		if (!ObjectFrameBounds::Get(scene, id, corners, true) || !include(corners))
			return false;
	}
	return !scene.GetObjects().empty();
}

bool CenteredBounds(const Scene &scene, ModelManager &models, Corners &relativeCorners,
                    DirectX::XMFLOAT3 &center) {
	std::array<double, 3> low{std::numeric_limits<double>::infinity(),
	                          std::numeric_limits<double>::infinity(),
	                          std::numeric_limits<double>::infinity()};
	std::array<double, 3> high{-low[0], -low[1], -low[2]};
	if (!VisitBounds(scene, models, [&](const Corners &corners) {
		    for (const auto &point : corners) {
			    if (!MathUtils::IsFinite(point))
				    return false;
			    const std::array<double, 3> value{point.x, point.y, point.z};
			    for (std::size_t i = 0; i < value.size(); ++i) {
				    low[i] = (std::min)(low[i], value[i]);
				    high[i] = (std::max)(high[i], value[i]);
			    }
		    }
		    return true;
	    }))
		return false;

	center = {static_cast<float>((low[0] + high[0]) * 0.5),
	          static_cast<float>((low[1] + high[1]) * 0.5),
	          static_cast<float>((low[2] + high[2]) * 0.5)};
	if (!MathUtils::IsFinite(center))
		return false;

	// 各軸で最小値か最大値を選び、中心を原点とする8頂点に変換する。
	for (std::size_t i = 0; i < relativeCorners.size(); ++i) {
		relativeCorners[i] = {
		    static_cast<float>(((i & 1) ? high[0] : low[0]) - center.x),
		    static_cast<float>(((i & 2) ? high[1] : low[1]) - center.y),
		    static_cast<float>(((i & 4) ? high[2] : low[2]) - center.z)};
	}

	return true;
}

// 最終のfloat加算後の形状を調べ、面との距離を許容範囲内に収める。
bool FitsSurface(const Scene &scene, ModelManager &models,
                 const ModelPlacement::Surface &surface,
                 const DirectX::XMFLOAT3 &center, const DirectX::XMFLOAT3 &delta) {
	constexpr float kSurfaceClearance = 0.0001f;
	constexpr float kRoundoffFactor = 8.0f;
	const std::array<float, 3> normal{
	    surface.normal.x, surface.normal.y, surface.normal.z};
	const std::array<float, 3> at{
	    surface.position.x, surface.position.y, surface.position.z};
	const auto nonzero = std::ranges::find_if(normal, [](float value) { return value != 0; });
	if (nonzero == normal.end()) {
		return false;
	}
	const auto axis = static_cast<std::size_t>(nonzero - normal.begin());

	double closestDistance = std::numeric_limits<double>::infinity();
	double largestDistance = 0;

	const bool validBounds = VisitBounds(scene, models, [&](const Corners &box) {
		for (const auto &point : box) {
			if (!MathUtils::IsFinite(point)) {
				return false;
			}

			const std::array<float, 3> value{point.x, point.y, point.z};
			const double distance =
			    (double(value[axis]) - at[axis]) * normal[axis];
			closestDistance = (std::min)(closestDistance, distance);
			largestDistance = (std::max)(largestDistance, std::abs(distance));
		}
		return true;
	});
	if (!validBounds)
		return false;

	const std::array<float, 3> originalCenter{center.x, center.y,
	                                          center.z};
	const std::array<float, 3> movement{delta.x, delta.y, delta.z};
	const double tolerance =
	    kSurfaceClearance +
	    kRoundoffFactor * std::numeric_limits<float>::epsilon() *
	        (std::max)({1.0, std::abs(double(at[axis])), largestDistance,
	                    std::abs(double(originalCenter[axis])),
	                    std::abs(double(movement[axis]))});
	return !(closestDistance < 0 || closestDistance > tolerance);
}
} // namespace

bool ScenePlacement::Place(Scene &objects, const Scene &target, const Ray &ray,
                           ModelManager &models,
                           std::optional<DirectX::XMFLOAT3> grid,
                           float planeHeight) {
	ModelPlacement::Surface surface;

	if (!ModelPlacement::GetSurface(ray, target, surface, planeHeight)) {
		return false;
	}

	Corners bounds;
	DirectX::XMFLOAT3 center, placedCenter;

	if (!CenteredBounds(objects, models, bounds, center) ||
	    !ModelPlacement::GetSurfaceTranslation(surface, bounds, placedCenter)) {
		return false;
	}

	if (grid && !ModelPlacement::SnapAlongSurface(surface, *grid, placedCenter)) {
		return false;
	}

	const DirectX::XMFLOAT3 delta{placedCenter.x - center.x,
	                              placedCenter.y - center.y,
	                              placedCenter.z - center.z};
	if (!MathUtils::IsFinite(delta)) {
		return false;
	}

	const auto translate = [&delta](DirectX::XMFLOAT3 &position) {
		position = {position.x + delta.x, position.y + delta.y,
		            position.z + delta.z};
	};

	return objects.ApplyTransaction([&](Scene &working) {
		for (const auto &[id, data] : working.GetObjects()) {
			auto *object = working.FindObject(id);

			if (object->GetParentId() == 0) {
				translate(object->transform.translation);
			}

			if (object->respawn) {
				auto &respawn = *object->respawn;
				respawn.threshold += respawn.Coordinate(delta);
				translate(respawn.position);
			}
		}

		const bool validBounds = surface.onSurface
		    ? FitsSurface(working, models, surface, center, delta)
		    : VisitBounds(working, models, [](const Corners &) { return true; });
		if (!validBounds)
			return false;

		return SceneSerializer::Validate(working);
	});
}
