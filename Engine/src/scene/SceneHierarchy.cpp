#include "scene/SceneHierarchy.h"

#include "math/MathUtils.h"
#include "math/TransformUtils.h"
#include "scene/Scene.h"

#include <cmath>
#include <format>
#include <set>
#include <unordered_map>
#include <utility>

namespace {
/// <summary>
/// ローカルSRTを親のワールド行列と向きへ合成する
/// </summary>
/// <param name="local">有効なローカル変形</param>
/// <param name="parent">親の合成結果。nullptrはルート</param>
/// <param name="world">成功時だけ置き換える合成結果</param>
/// <returns>true:成功 false:変形を有限な可逆行列で表現できない</returns>
bool TryComposeWorldTransform(const Transform &local, const SceneWorldTransform *parent,
                              SceneWorldTransform &world) {
	using namespace DirectX;

	if (!TransformUtils::IsValid(local)) {
		return false;
	}

	SceneWorldTransform result;
	auto matrix = TransformUtils::MakeWorldMatrix(local);
	result.rotation = local.rotation;

	if (parent) {
		matrix = matrix * XMLoadFloat4x4(&parent->matrix);
		const auto rotation =
		    XMMatrixRotationQuaternion(XMLoadFloat4(&local.rotation)) *
		    XMMatrixRotationQuaternion(XMLoadFloat4(&parent->rotation));
		XMStoreFloat4(
		    &result.rotation,
		    XMQuaternionNormalize(XMQuaternionRotationMatrix(rotation)));
	}

	XMStoreFloat4x4(&result.matrix, matrix);
	XMFLOAT4X4 inverse;

	if (!TransformUtils::TryInverseWorldMatrix(result.matrix, inverse)) {
		return false;
	}

	world = result;
	return true;
}

// 評価順は同じ階層から取得した、親が子より先に並ぶ全物体の一覧。
bool ComposeWorldTransforms(const Scene &scene,
                            std::span<const SceneObjectId> order,
                            SceneHierarchy::WorldTransforms &transforms,
                            SceneHierarchy::EvaluationError *error) {
	SceneHierarchy::WorldTransforms result;
	for (const auto id : order) {
		const auto &object = *scene.FindObject(id);
		const auto parentId = object.GetParentId();
		const auto *parent = parentId == 0 ? nullptr : &result.at(parentId);
		SceneWorldTransform world;
		if (!TryComposeWorldTransform(object.transform, parent, world)) {
			if (error)
				*error = {id, std::format("変形をワールド座標に合成できません。物体ID: {}", id)};
			return false;
		}
		result.emplace(id, world);
	}
	transforms.swap(result);
	return true;
}

/// <summary>
/// 親のワールド変形を取得する。ルートの場合は単位変形を返す
/// </summary>
/// <param name="scene">親を取得するシーン</param>
/// <param name="parent">親ID。0はルート</param>
/// <param name="world">成功時だけ置き換える親の変形</param>
/// <returns>true:成功 false:親子関係や変形が無効</returns>
bool GetParentTransform(const Scene &scene, SceneObjectId parent,
                        SceneWorldTransform &world) {
	if (parent == 0) {
		world = {};
		return true;
	}

	return SceneHierarchy::GetWorldTransform(scene, parent, world);
}

bool TryLocalTransform(const DirectX::XMFLOAT4X4 &world,
                       const SceneWorldTransform &parent, Transform &local) {
	using namespace DirectX;
	XMFLOAT4X4 inverse, relative;
	if (!TransformUtils::TryInverseWorldMatrix(parent.matrix, inverse))
		return false;

	XMStoreFloat4x4(&relative, XMLoadFloat4x4(&world) * XMLoadFloat4x4(&inverse));
	return TransformUtils::TryFromWorldMatrix(relative, local);
}

bool TryLocalPosition(const DirectX::XMFLOAT3 &world,
                      const SceneWorldTransform &parent, DirectX::XMFLOAT3 &local) {
	using namespace DirectX;
	XMFLOAT4X4 inverse;
	if (!TransformUtils::TryInverseWorldMatrix(parent.matrix, inverse))
		return false;
	XMStoreFloat3(&local, XMVector3TransformCoord(XMLoadFloat3(&world),
	                                             XMLoadFloat4x4(&inverse)));
	return true;
}

bool ApplyLocalTransform(SceneObject &object, const Transform &local,
                         const SceneWorldTransform &parent) {
	SceneWorldTransform world;
	if (!TryComposeWorldTransform(local, &parent, world))
		return false;
	object.transform = local;
	return true;
}

bool CollectSelectionIds(const Scene &scene, std::span<const SceneObjectId> ids,
                         std::set<SceneObjectId> &selected) {
	for (const auto id : ids) {
		if (!scene.Contains(id) || !selected.insert(id).second)
			return false;
	}
	return true;
}
} // namespace

bool SceneHierarchy::GetEvaluationOrder(const Scene &scene,
                                        std::vector<SceneObjectId> &order,
                                        EvaluationError *error) {
	std::vector<SceneObjectId> result;
	result.reserve(scene.GetObjects().size());
	enum class Visit { VISITING, COMPLETE };
	struct PendingVisit {
		SceneObjectId id;
		Visit *state;
	};
	std::unordered_map<SceneObjectId, Visit> visits;
	visits.reserve(scene.GetObjects().size());
	std::vector<PendingVisit> pending;

	for (const auto &[id, object] : scene.GetObjects()) {
		auto current = id;

		while (current != 0) {
			const auto [visit, inserted] =
			    visits.try_emplace(current, Visit::VISITING);
			if (!inserted) {
				if (visit->second == Visit::VISITING) {
					if (error)
						*error = {current, std::format("親子関係が循環しています。物体ID: {}", current)};
					return false;
				}
				break;
			}
			const auto *node = current == id ? &object : scene.FindObject(current);
			if (!node) {
				if (error)
					*error = {pending.back().id,
					          std::format("親の物体が存在しません。親ID: {}", current)};
				return false;
			}
			pending.push_back({current, &visit->second});
			current = node->GetParentId();
		}

		// 子から親へたどった経路を、親から子の順に確定する。
		while (!pending.empty()) {
			const auto [nodeId, visit] = pending.back();
			*visit = Visit::COMPLETE;
			result.push_back(nodeId);
			pending.pop_back();
		}
	}

	order.swap(result);
	if (error)
		*error = {};
	return true;
}

std::vector<SceneObjectId> SceneHierarchy::GetChildren(const Scene &scene,
                                                       SceneObjectId parent) {
	std::vector<SceneObjectId> result;

	for (const auto &[id, object] : scene.GetObjects()) {
		if (object.GetParentId() == parent) {
			result.push_back(id);
		}
	}

	return result;
}

bool SceneHierarchy::GetSubtree(const Scene &scene, SceneObjectId id,
                                std::vector<SceneObjectId> &objects) {
	return ExpandSelection(scene, std::span{&id, 1}, objects);
}

bool SceneHierarchy::GetSelectionRoots(const Scene &scene,
                                       std::span<const SceneObjectId> ids,
                                       std::vector<SceneObjectId> &roots) {
	std::vector<SceneObjectId> order, result;
	std::set<SceneObjectId> selected;
	if (ids.empty() || !GetEvaluationOrder(scene, order) ||
	    !CollectSelectionIds(scene, ids, selected))
		return false;

	for (const auto id : ids) {
		auto parent = scene.FindObject(id)->GetParentId();
		while (parent != 0 && !selected.contains(parent))
			parent = scene.FindObject(parent)->GetParentId();
		if (parent == 0)
			result.push_back(id);
	}

	roots.swap(result);
	return true;
}

bool SceneHierarchy::ExpandSelection(const Scene &scene,
                                     std::span<const SceneObjectId> ids,
                                     std::vector<SceneObjectId> &objects) {
	std::vector<SceneObjectId> order, result;
	std::set<SceneObjectId> included;
	if (ids.empty() || !GetEvaluationOrder(scene, order) ||
	    !CollectSelectionIds(scene, ids, included))
		return false;

	// 親が先に評価されるので、選択された祖先からすべての子へ展開できる。
	for (const auto id : order) {
		if (included.contains(id) ||
		    included.contains(scene.FindObject(id)->GetParentId())) {
			included.insert(id);
			result.push_back(id);
		}
	}

	objects.swap(result);
	return true;
}

bool SceneHierarchy::BuildWorldTransforms(const Scene &scene,
                                          WorldTransforms &transforms,
                                          std::vector<SceneObjectId> *evaluationOrder,
                                          EvaluationError *error) {
	std::vector<SceneObjectId> order;

	if (!GetEvaluationOrder(scene, order, error) ||
	    !ComposeWorldTransforms(scene, order, transforms, error)) {
		return false;
	}
	if (evaluationOrder)
		evaluationOrder->swap(order);
	return true;
}

bool SceneHierarchy::GetWorldPosition(const Scene &scene, SceneObjectId id,
                                      DirectX::XMFLOAT3 &position) {
	SceneWorldTransform transform;
	if (!GetWorldTransform(scene, id, transform))
		return false;
	position = transform.GetPosition();
	return true;
}

bool SceneHierarchy::GetWorldTransform(const Scene &scene, SceneObjectId id,
                                       SceneWorldTransform &transform) {
	if (id == 0) {
		return false;
	}

	std::vector<const Transform *> localTransforms;
	// 物体数を超えて親をたどる場合は、同じ物体を再訪している。
	const auto objectCount = scene.GetObjects().size();
	auto current = id;

	while (current != 0) {
		const auto *object = scene.FindObject(current);

		if (!object || localTransforms.size() == objectCount) {
			return false;
		}

		localTransforms.push_back(&object->transform);
		current = object->GetParentId();
	}

	SceneWorldTransform result;

	// 取得済みのローカル変形を親から子へ合成する。
	for (auto it = localTransforms.rbegin(); it != localTransforms.rend(); ++it) {
		SceneWorldTransform next;

		if (!TryComposeWorldTransform(**it, &result, next)) {
			return false;
		}

		result = next;
	}

	transform = result;
	return true;
}

bool SceneHierarchy::SetParent(Scene &scene, SceneObjectId id,
                               SceneObjectId parent, bool keepWorld) {
	auto *object = scene.FindObject(id);
	std::vector<SceneObjectId> order;

	if (!object || id == parent || (parent != 0 && !scene.Contains(parent)) ||
	    !GetEvaluationOrder(scene, order)) {
		return false;
	}

	if (object->GetParentId() == parent) {
		return true;
	}

	for (auto ancestor = parent; ancestor != 0;
	     ancestor = scene.FindObject(ancestor)->GetParentId()) {
		if (ancestor == id) {
			return false;
		}
	}

	SceneWorldTransform parentWorld;

	if (!GetParentTransform(scene, parent, parentWorld)) {
		return false;
	}

	auto local = object->transform;

	if (keepWorld) {
		SceneWorldTransform world;
		if (!GetWorldTransform(scene, id, world) ||
		    !TryLocalTransform(world.matrix, parentWorld, local)) {
			return false;
		}
	}

	if (!ApplyLocalTransform(*object, local, parentWorld)) {
		return false;
	}

	object->parentId_ = parent;
	return true;
}

bool SceneHierarchy::SetWorldTransform(Scene &scene, SceneObjectId id,
                                       const DirectX::XMFLOAT4X4 &matrix) {
	auto *object = scene.FindObject(id);
	SceneWorldTransform parent;

	if (!object || !GetParentTransform(scene, object->GetParentId(), parent)) {
		return false;
	}

	Transform local;
	return TryLocalTransform(matrix, parent, local) &&
	       ApplyLocalTransform(*object, local, parent);
}

bool SceneHierarchy::SetWorldPosition(Scene &scene, SceneObjectId id,
                                      const DirectX::XMFLOAT3 &position) {
	auto *object = scene.FindObject(id);
	SceneWorldTransform parent;

	if (!object || !MathUtils::IsFinite(position) ||
	    !GetParentTransform(scene, object->GetParentId(), parent)) {
		return false;
	}

	auto local = object->transform;
	return TryLocalPosition(position, parent, local.translation) &&
	       ApplyLocalTransform(*object, local, parent);
}

bool SceneHierarchy::LookAt(Scene &scene, SceneObjectId id,
                            const DirectX::XMFLOAT3 &target) {
	using namespace DirectX;
	auto *object = scene.FindObject(id);
	SceneWorldTransform world, parent;
	XMFLOAT4X4 inverse;
	if (!object || !MathUtils::IsFinite(target) ||
	    !GetParentTransform(scene, object->GetParentId(), parent) ||
	    !TryComposeWorldTransform(object->transform, &parent, world) ||
	    !TransformUtils::TryInverseWorldMatrix(parent.matrix, inverse))
		return false;

	const auto position = world.GetPosition();
	const double direction[]{double(target.x) - position.x,
	                         double(target.y) - position.y,
	                         double(target.z) - position.z};
	if (direction[0] == 0 && direction[1] == 0 && direction[2] == 0)
		return true;

	// 親の拡縮・せん断も含めて方向を逆変換し、負のZ拡縮による反転を補正する。
	double localDirection[3]{};
	const double sign = object->transform.scale.z < 0 ? -1. : 1.;

	for (int axis = 0; axis < 3; ++axis) {
		for (int component = 0; component < 3; ++component)
			localDirection[axis] +=
			    direction[component] * inverse.m[component][axis] * sign;
	}

	const double length =
	    std::hypot(localDirection[0], localDirection[1], localDirection[2]);
	if (!std::isfinite(length) || length == 0)
		return false;
	const auto forward = XMVectorSet(float(localDirection[0] / length),
	                                 float(localDirection[1] / length),
	                                 float(localDirection[2] / length), 0);
	// +Yを優先し、真上・真下に近い場合は+Zを使って基底を作る。
	const auto up = std::abs(XMVectorGetY(forward)) < .9999f
	                    ? XMVectorSet(0, 1, 0, 0)
	                    : XMVectorSet(0, 0, 1, 0);
	const auto right = XMVector3Normalize(XMVector3Cross(up, forward));
	const XMMATRIX basis(right, XMVector3Cross(forward, right), forward,
	                     XMVectorSet(0, 0, 0, 1));
	auto local = object->transform;
	XMStoreFloat4(&local.rotation,
	              XMQuaternionNormalize(XMQuaternionRotationMatrix(basis)));
	if (!TryComposeWorldTransform(local, &parent, world))
		return false;
	object->transform.rotation = local.rotation;
	return true;
}

bool SceneHierarchy::SetWorldPose(Scene &scene, SceneObjectId id,
                                  const DirectX::XMFLOAT3 &position,
                                  const DirectX::XMFLOAT4 &rotation) {
	using namespace DirectX;
	auto *object = scene.FindObject(id);
	SceneWorldTransform parent;
	XMFLOAT4 normalized;
	if (!object || !MathUtils::IsFinite(position) ||
	    !TransformUtils::TryNormalizeRotation(rotation, normalized) ||
	    !GetParentTransform(scene, object->GetParentId(), parent)) {
		return false;
	}
	auto local = object->transform;
	if (!TryLocalPosition(position, parent, local.translation))
		return false;
	const auto relative =
	    XMMatrixRotationQuaternion(XMLoadFloat4(&normalized)) *
	    XMMatrixTranspose(
	        XMMatrixRotationQuaternion(XMLoadFloat4(&parent.rotation)));
	XMStoreFloat4(&local.rotation,
	              XMQuaternionNormalize(XMQuaternionRotationMatrix(relative)));
	return ApplyLocalTransform(*object, local, parent);
}

bool SceneHierarchy::SetWorldPositions(
    Scene &scene, const std::map<SceneObjectId, DirectX::XMFLOAT3> &positions) {
	if (positions.empty()) {
		return false;
	}

	for (const auto &[id, position] : positions) {
		if (!scene.Contains(id) || !MathUtils::IsFinite(position)) {
			return false;
		}
	}

	return scene.ApplyTransaction([&](Scene &working) {
		std::vector<SceneObjectId> order;

		if (!GetEvaluationOrder(working, order)) {
			return false;
		}

		for (const auto id : order) {
			const auto found = positions.find(id);

			if (found == positions.end()) {
				continue;
			}

			SceneWorldTransform current;

			if (!GetWorldTransform(working, id, current)) {
				return false;
			}

			const auto position = current.GetPosition();
			const auto &desired = found->second;

			if (position.x == desired.x && position.y == desired.y &&
			    position.z == desired.z) {
				continue;
			}

			if (!SetWorldPosition(working, id, desired)) {
				return false;
			}
		}

		WorldTransforms transforms;
		return ComposeWorldTransforms(working, order, transforms, nullptr);
	});
}
