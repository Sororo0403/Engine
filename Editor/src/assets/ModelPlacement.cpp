#include "assets/ModelPlacement.h"
#include "scene/SceneActivity.h"

#include "math/MathUtils.h"
#include "math/Ray.h"
#include "physics/ColliderUtils.h"
#include "scene/Scene.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace {
DirectX::XMFLOAT3 PointAlongRay(const Ray &ray, double distance) {
	return {
	    static_cast<float>(ray.origin.x + ray.direction.x * distance),
	    static_cast<float>(ray.origin.y + ray.direction.y * distance),
	    static_cast<float>(ray.origin.z + ray.direction.z * distance),
	};
}
}

bool ModelPlacement::GetFallbackSurface(const Ray &ray, Surface &surface,
                                        float planeHeight) {
	const auto &direction = ray.direction;

	std::optional<double> planeDistance;

	if (std::abs(direction.y) > kParallelTolerance) {
		const double intersection =
		    (double(planeHeight) - ray.origin.y) / direction.y;

		if (intersection >= 0.0 && intersection <= ray.maxDistance) {
			planeDistance = intersection;
		}
	}

	const double fallbackDistance = (std::min)(kDefaultDistance, ray.maxDistance * 0.5f);
	const auto result = PointAlongRay(ray, planeDistance.value_or(fallbackDistance));

	if (!MathUtils::IsFinite(result)) {
		return false;
	}

	surface = {result, {}, planeDistance.has_value()};
	if (planeDistance) {
		surface.position.y = planeHeight;
		surface.normal = {0.0f, 1.0f, 0.0f};
	}
	return true;
}

std::optional<std::size_t> ModelPlacement::Surface::GetNormalAxis() const {
	const std::array components{normal.x, normal.y, normal.z};
	const auto isNonzero = [](float component) { return component != 0.0f; };
	const auto axis = std::ranges::find_if(components, isNonzero);
	if (axis == components.end() || std::abs(*axis) != 1.0f ||
	    std::ranges::any_of(axis + 1, components.end(), isNonzero)) {
		return std::nullopt;
	}
	return static_cast<std::size_t>(axis - components.begin());
}

namespace {
constexpr std::array kComponents{
    &DirectX::XMFLOAT3::x, &DirectX::XMFLOAT3::y, &DirectX::XMFLOAT3::z};

struct SurfaceIntersection {
	double distance{};
	DirectX::XMFLOAT3 normal;
};

/// <summary>
/// ボックスとの最初の交点と外向き法線を求める。内部からは出口の面を使用する
/// </summary>
std::optional<SurfaceIntersection> IntersectSurface(const Ray &ray, const AxisAlignedBox &box) {
	const std::array<double, 3> origin{ray.origin.x, ray.origin.y,
	                                   ray.origin.z};
	const std::array<double, 3> direction{ray.direction.x, ray.direction.y,
	                                      ray.direction.z};
	const std::array<double, 3> low{box.minimum.x, box.minimum.y,
	                                box.minimum.z};
	const std::array<double, 3> high{box.maximum.x, box.maximum.y,
	                                 box.maximum.z};
	struct Boundary {
		double distance{};
		std::array<float, 3> normal{};
	};
	Boundary entry{-std::numeric_limits<double>::infinity()};
	Boundary exit{std::numeric_limits<double>::infinity()};

	// 角に同時に当たる場合は床となるY面を優先する。
	for (const auto axis : {1, 0, 2}) {
		if (direction[axis] == 0.0) {
			if (origin[axis] < low[axis] || origin[axis] > high[axis]) {
				return std::nullopt;
			}

			continue;
		}

		double first = (low[axis] - origin[axis]) / direction[axis];
		double last = (high[axis] - origin[axis]) / direction[axis];
		float sign = -1.0f;

		if (first > last) {
			std::swap(first, last);
			sign = 1.0f;
		}

		if (first > entry.distance) {
			entry = {first};
			entry.normal[axis] = sign;
		}

		if (last < exit.distance) {
			exit = {last};
			exit.normal[axis] = -sign;
		}

		if (entry.distance > exit.distance) {
			return std::nullopt;
		}
	}

	const auto &hit = entry.distance >= 0.0 ? entry : exit;
	if (!(hit.distance >= 0.0 && hit.distance <= ray.maxDistance)) {
		return std::nullopt;
	}

	return SurfaceIntersection{hit.distance, {hit.normal[0], hit.normal[1], hit.normal[2]}};
}

struct SurfaceHit {
	SurfaceIntersection intersection;
	AxisAlignedBox box;
};

std::optional<SurfaceHit> FindClosestSurface(const Ray &ray, const Scene &scene) {
	std::optional<SurfaceHit> closest;

	for (const auto &[id, object] : scene.GetObjects()) {
		AxisAlignedBox box;

		if (!object.collider || !SceneActivity::IsActive(scene, id) ||
		    !ColliderUtils::GetWorldBounds(*object.collider, scene, id, box)) {
			continue;
		}

		const auto hit = IntersectSurface(ray, box);
		if (!hit || (closest && hit->distance >= closest->intersection.distance)) {
			continue;
		}

		closest = SurfaceHit{*hit, box};
	}
	return closest;
}
} // namespace

bool ModelPlacement::GetSurface(const Ray &ray, const Scene &scene,
                                Surface &surface, float planeHeight) {
	if (!std::isfinite(planeHeight) || !MathUtils::IsFinite(ray.origin) ||
	    !MathUtils::IsFinite(ray.direction) ||
	    !std::isfinite(ray.maxDistance) || ray.maxDistance <= 0.0f) {
		return false;
	}

	const auto &direction = ray.direction;
	const float lengthSquared = direction.x * direction.x +
	                            direction.y * direction.y +
	                            direction.z * direction.z;

	if (!std::isfinite(lengthSquared) ||
	    std::abs(lengthSquared - 1.0f) > kDirectionTolerance) {
		return false;
	}

	Surface result;

	if (!GetFallbackSurface(ray, result, planeHeight)) {
		return false;
	}

	const auto closest = FindClosestSurface(ray, scene);

	if (closest) {
		const auto &[intersection, box] = *closest;
		const auto &[distance, normal] = intersection;
		result.position = PointAlongRay(ray, distance);
		// 面に垂直な成分はレイの丸め誤差を含めず、ボックスの面と一致させる。
		result.normal = normal;
		const auto axis = result.GetNormalAxis();
		if (!axis)
			return false;
		const auto component = kComponents[*axis];
		const auto &face = normal.*component > 0.0f ? box.maximum : box.minimum;
		result.position.*component = face.*component;
		result.onSurface = true;
	}

	if (!MathUtils::IsFinite(result.position)) {
		return false;
	}

	surface = result;
	return true;
}

bool ModelPlacement::GetSurfaceTranslation(
    const Surface &surface, const std::array<DirectX::XMFLOAT3, 8> &bounds,
    DirectX::XMFLOAT3 &translation) {
	if (!MathUtils::IsFinite(surface.position) ||
	    !MathUtils::IsFinite(surface.normal)) {
		return false;
	}

	if (!std::ranges::all_of(bounds, [](const auto &point) {
	        return MathUtils::IsFinite(point);
	    }))
		return false;

	if (!surface.onSurface) {
		translation = surface.position;
		return true;
	}

	const std::array<float, 3> n{surface.normal.x, surface.normal.y,
	                             surface.normal.z};
	const std::array<float, 3> p{surface.position.x, surface.position.y,
	                             surface.position.z};
	const auto normalAxis = surface.GetNormalAxis();
	if (!normalAxis) {
		return false;
	}
	const auto axis = *normalAxis;

	double support = std::numeric_limits<double>::infinity();
	double opposite = -std::numeric_limits<double>::infinity();

	for (const auto &point : bounds) {
		const std::array<float, 3> value{point.x, point.y, point.z};
		support =
		    (std::min)(support, static_cast<double>(value[axis]) * n[axis]);
		opposite =
		    (std::max)(opposite, static_cast<double>(value[axis]) * n[axis]);
	}

	auto result = p;
	const double target = p[axis] + (kSurfaceClearance - support) * n[axis];
	result[axis] = static_cast<float>(target);

	// 移動成分の丸めが面の内側へ向く場合は、外側の隣接値を選ぶ。
	if ((static_cast<double>(result[axis]) - target) * n[axis] < 0.0) {
		result[axis] = std::nextafter(
		    result[axis], n[axis] * std::numeric_limits<float>::infinity());
	}

	const DirectX::XMFLOAT3 position{result[0], result[1], result[2]};

	if (!MathUtils::IsFinite(position)) {
		return false;
	}

	// 実際のfloat加算でも面の内側へ入り込まず、接する位置を表現できることを確認する。
	double gap = std::numeric_limits<double>::infinity();

	for (const auto &point : bounds) {
		const std::array<float, 3> value{point.x, point.y, point.z};
		const float world = value[axis] + result[axis];

		if (!std::isfinite(world)) {
			return false;
		}

		gap = (std::min)(gap, (static_cast<double>(world) - p[axis]) * n[axis]);
	}

	const double coordinateScale =
	    (std::max)(std::abs(static_cast<double>(p[axis])), opposite - support);
	if (!IsWithinContactTolerance(gap, coordinateScale, kRoundoffFactor)) {
		return false;
	}

	translation = position;
	return true;
}

bool ModelPlacement::IsWithinContactTolerance(double distance, double coordinateScale,
                                              float roundoffFactor) {
	if (!std::isfinite(coordinateScale) || coordinateScale < 0.0 ||
	    !std::isfinite(roundoffFactor) || roundoffFactor < 0.0f) {
		return false;
	}
	const double tolerance = kSurfaceClearance +
	    roundoffFactor * std::numeric_limits<float>::epsilon() *
	        (std::max)(1.0, coordinateScale);
	return std::isfinite(tolerance) && distance >= 0.0 && distance <= tolerance;
}

bool ModelPlacement::SnapAlongSurface(const Surface &surface,
                                     const DirectX::XMFLOAT3 &step,
                                     DirectX::XMFLOAT3 &position) {
	DirectX::XMFLOAT3 snapped;
	if (!MathUtils::SnapToGrid(position, step, snapped)) {
		return false;
	}

	if (surface.onSurface) {
		const auto axis = surface.GetNormalAxis();
		if (!axis)
			return false;
		const auto component = kComponents[*axis];
		snapped.*component = position.*component;
	}

	position = snapped;
	return true;
}
