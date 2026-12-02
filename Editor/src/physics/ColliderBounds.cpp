#include "physics/ColliderBounds.h"

#include "graphics/render/DebugLine.h"
#include "math/MathUtils.h"
#include "math/TransformUtils.h"
#include "scene/Scene.h"
#include "scene/SceneHierarchy.h"
#include "scene/SceneRenderer.h"
#include <cmath>
#include <numbers>

#include <array>

namespace {

void EmitBoxEdges(const DirectX::XMFLOAT3 &halfExtents, const auto &line) {
	std::array<DirectX::XMFLOAT3, 8> corners;
	for (unsigned i = 0; i < 8; ++i)
		corners[i] = {(i & 1) ? halfExtents.x : -halfExtents.x,
		              (i & 2) ? halfExtents.y : -halfExtents.y,
		              (i & 4) ? halfExtents.z : -halfExtents.z};
	for (unsigned i = 0; i < 8; ++i)
		for (unsigned axis : {1u, 2u, 4u})
			if (!(i & axis))
				line(corners[i], corners[i | axis]);
}

} // namespace

bool ColliderBounds::Update(SceneRenderer &renderer, const Scene &scene,
                            std::span<const SceneObjectId> selected) const {
	for (const auto id : selected) {
		if (scene.Contains(id) && !Update(renderer, scene, id)) {
			return false;
		}
	}
	return true;
}

bool ColliderBounds::Update(SceneRenderer &renderer, const Scene &scene,
                            SceneObjectId id) const {
	const auto *object = scene.FindObject(id);
	if (!object)
		return false;
	if (!object->collider)
		return true;
	SceneWorldTransform world;
	std::vector<DebugLine> lines;
	if (!SceneHierarchy::GetWorldTransform(scene, id, world) ||
	    !BuildLines(*object->collider, world.matrix, lines))
		return false;
	for (const auto &line : lines)
		if (!renderer.AddDebugLine(line))
			return false;
	return true;
}

bool ColliderBounds::BuildLines(const Collider &collider,
                                const DirectX::XMFLOAT4X4 &matrix,
                                std::vector<DebugLine> &lines) const {
	DirectX::XMFLOAT4X4 inverse;
	if (!collider.IsValid() ||
	    !TransformUtils::TryInverseWorldMatrix(matrix, inverse))
		return false;
	const auto world = DirectX::XMLoadFloat4x4(&matrix);
	std::vector<DebugLine> next;
	bool valid = true;
	const auto point = [&](DirectX::XMFLOAT3 local) {
		local = {local.x + collider.center.x, local.y + collider.center.y,
		         local.z + collider.center.z};
		DirectX::XMFLOAT3 result;
		DirectX::XMStoreFloat3(&result,
		                       DirectX::XMVector3TransformCoord(
		                           DirectX::XMLoadFloat3(&local), world));
		valid &= MathUtils::IsFinite(result);
		return result;
	};
	const auto line = [&](const DirectX::XMFLOAT3 &a,
	                      const DirectX::XMFLOAT3 &b) {
		next.push_back({point(a), point(b), color_});
	};

	if (collider.shape == Collider::Shape::BOX) {
		EmitBoxEdges(collider.halfExtents, line);
	} else {
		const float radius = collider.radius;
		const auto circle = [&](int plane, float y, float start, float end,
		                        int segments) {
			const auto at = [&](float angle) {
				const float a = std::cos(angle) * radius,
				            b = std::sin(angle) * radius;
				return plane == 0   ? DirectX::XMFLOAT3{a, b + y, 0}
				       : plane == 1 ? DirectX::XMFLOAT3{0, b + y, a}
				                    : DirectX::XMFLOAT3{a, y, b};
			};
			for (int i = 0; i < segments; ++i)
				line(at(start + (end - start) * i / segments),
				     at(start + (end - start) * (i + 1) / segments));
		};
		const float pi = std::numbers::pi_v<float>;

		if (collider.shape == Collider::Shape::SPHERE) {
			for (int plane = 0; plane < 3; ++plane)
				circle(plane, 0, 0, 2 * pi, kCircleSegments);
		} else {
			const float height = collider.halfHeight;
			for (float y : {-height, height})
				circle(2, y, 0, 2 * pi, kCircleSegments);
			for (int plane = 0; plane < 2; ++plane) {
				circle(plane, height, 0, pi, kCircleSegments / 2);
				circle(plane, -height, pi, 2 * pi, kCircleSegments / 2);
			}

			for (const DirectX::XMFLOAT3 p :
			     std::array<DirectX::XMFLOAT3, 4>{{{radius, 0, 0},
			                                       {-radius, 0, 0},
			                                       {0, 0, radius},
			                                       {0, 0, -radius}}})
				line({p.x, -height, p.z}, {p.x, height, p.z});
		}
	}

	if (!valid)
		return false;
	lines = std::move(next);
	return true;
}
