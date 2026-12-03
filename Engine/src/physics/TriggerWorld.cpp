#include "physics/TriggerWorld.h"

#include "physics/ColliderUtils.h"
#include "scene/Scene.h"
#include "scene/SceneActivity.h"
#include "scene/SceneHierarchy.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <exception>
#include <set>
#include <utility>

namespace {
/// <summary>
/// 回転・拡縮が変わらず、位置だけを直線補間できる合成行列か確認する
/// </summary>
bool SameBasis(const DirectX::XMFLOAT4X4 &a, const DirectX::XMFLOAT4X4 &b) {
	for (int i = 0; i < 3; ++i)
		for (int j = 0; j < 3; ++j)
			if (std::abs(double(a.m[i][j]) - b.m[i][j]) >
			    .00001 * (std::max)({1., std::abs(double(a.m[i][j])),
			                         std::abs(double(b.m[i][j]))}))
				return false;
	return true;
}
} // namespace

bool TriggerWorld::Reset(const Scene &scene) {
	TriggerWorld candidate;

	if (!candidate.Update(scene)) {
		return false;
	}

	*this = std::move(candidate);
	return true;
}

bool TriggerWorld::Update(const Scene &scene,
                          std::span<const SceneObjectId> teleported) {
	try {
		ShapeMap shapes;
		std::set<SceneObjectId> changed;
		if (!BuildShapes(scene, shapes, changed))
			return false;

		const auto pairs = FindCandidatePairs(shapes, changed);

		std::vector<TriggerContact> contacts;
		std::vector<TriggerEvent> events;

		if (!EvaluateContacts(shapes, pairs, teleported, contacts, events))
			return false;

		shapes_.swap(shapes);
		contacts_.swap(contacts);
		events_.swap(events);
		return true;
	} catch (const std::exception &) {
		return false;
	}
}

bool TriggerWorld::BuildShapes(const Scene &scene, ShapeMap &shapes,
                               std::set<SceneObjectId> &changed) const {
	SceneHierarchy::WorldTransforms transforms;
	SceneActivity::States active;

	if (!SceneActivity::BuildStatesAndWorldTransforms(scene, active, transforms)) {
		return false;
	}

	for (const auto &[id, object] : scene.GetObjects()) {
		if (!active.at(id) || !object.collider) {
			continue;
		}

		const auto &matrix = transforms.at(id).matrix;
		const auto previous = shapes_.find(id);
		if (previous != shapes_.end() &&
		    previous->second.collider == *object.collider &&
		    std::memcmp(&previous->second.matrix, &matrix, sizeof(matrix)) == 0) {
			shapes.emplace(id, previous->second);
			continue;
		}

		AxisAlignedBox bounds;

		if (!ColliderUtils::GetWorldBounds(
		        *object.collider, transforms.at(id).matrix, bounds)) {
			return false;
		}

		WorldCollider geometry;
		std::string error;
		if (!WorldCollider::Create(*object.collider,
		                           transforms.at(id).matrix, geometry,
		                           error))
			return false;
		changed.insert(id);
		shapes.emplace(id, Shape{bounds, object.collider->filter,
		                         object.collider->isTrigger,
		                         *object.collider, transforms.at(id).matrix,
		                         std::move(geometry)});
	}
	return true;
}

std::set<TriggerContact> TriggerWorld::FindCandidatePairs(
    const ShapeMap &shapes, const std::set<SceneObjectId> &changed) const {
	// 変化した形状の組と、Stay・Exitの確認が必要な前回の接触だけを調べる。
	std::set<TriggerContact> pairs(contacts_.begin(), contacts_.end());

	for (const auto &[id, shape] : shapes) {
		if (!shape.trigger) {
			continue;
		}

		const bool triggerChanged = changed.contains(id);
		for (const auto &[other, otherShape] : shapes) {
			if (id != other && (triggerChanged || changed.contains(other)) &&
			    shape.filter.CanCollide(otherShape.filter)) {
				pairs.insert(
				    {(std::min)(id, other), (std::max)(id, other)});
			}
		}
	}
	return pairs;
}

bool TriggerWorld::AppendCrossingEvents(
    const TriggerContact &pair, const Shape &a, const Shape &b,
    std::span<const SceneObjectId> teleported,
    std::vector<TriggerEvent> &events) const {
	const auto oldA = shapes_.find(pair.first),
	           oldB = shapes_.find(pair.second);
	const auto continuous = [&](SceneObjectId id) {
		return std::find(teleported.begin(), teleported.end(),
		                 id) == teleported.end();
	};
	if (oldA != shapes_.end() && oldB != shapes_.end() &&
	    oldA->second.collider == a.collider &&
	    oldB->second.collider == b.collider &&
	    SameBasis(oldA->second.matrix, a.matrix) &&
	    SameBasis(oldB->second.matrix, b.matrix) &&
	    continuous(pair.first) && continuous(pair.second)) {
		const auto &a0 = oldA->second.matrix,
		           &a1 = a.matrix,
		           &b0 = oldB->second.matrix,
		           &b1 = b.matrix;
		DirectX::XMFLOAT3 relative{
		    (a1._41 - a0._41) - (b1._41 - b0._41),
		    (a1._42 - a0._42) - (b1._42 - b0._42),
		    (a1._43 - a0._43) - (b1._43 - b0._43)};
		bool crosses = false;
		if (!oldA->second.geometry.Crosses(oldB->second.geometry,
		                                   relative, kMinimumDepth,
		                                   crosses))
			return false;
		if (crosses) {
			events.push_back({pair, TriggerEvent::Type::ENTER});
			events.push_back({pair, TriggerEvent::Type::EXIT});
		}
	}
	return true;
}

bool TriggerWorld::EvaluateContacts(
    const ShapeMap &shapes, const std::set<TriggerContact> &pairs,
    std::span<const SceneObjectId> teleported,
    std::vector<TriggerContact> &contacts, std::vector<TriggerEvent> &events) const {
	for (const auto &pair : pairs) {
		const bool wasInside =
		    std::binary_search(contacts_.begin(), contacts_.end(), pair);
		const auto a = shapes.find(pair.first),
		           b = shapes.find(pair.second);
		const bool eligible = a != shapes.end() && b != shapes.end() &&
		                      (a->second.trigger || b->second.trigger) &&
		                      a->second.filter.CanCollide(b->second.filter);
		bool inside = false;
		if (eligible && !a->second.geometry.Overlaps(b->second.geometry,
		                                             kMinimumDepth, inside))
			return false;
		if (inside) {
			contacts.push_back(pair);
			events.push_back({pair, wasInside ? TriggerEvent::Type::STAY
			                                  : TriggerEvent::Type::ENTER});
		} else if (wasInside) {
			events.push_back({pair, TriggerEvent::Type::EXIT});
		} else if (eligible &&
		           !AppendCrossingEvents(pair, a->second, b->second, teleported, events)) {
			return false;
		}
	}
	return true;
}

void TriggerWorld::Clear() {
	shapes_.clear();
	contacts_.clear();
	events_.clear();
}
