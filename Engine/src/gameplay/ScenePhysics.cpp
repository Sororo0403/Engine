#include "gameplay/ScenePhysics.h"
#include "math/TransformUtils.h"
#include "physics/ColliderUtils.h"
#include "scene/Scene.h"
#include "scene/SceneActivity.h"
#include "scene/SceneHierarchy.h"
#include <algorithm>
#include <cmath>
#include <exception>
#include <format>
#include <stdexcept>
#include <vector>

namespace {
/// <summary>
/// 剛体の更新に影響する設定が同じか確認する。姿勢は別に同期する
/// </summary>
bool SameDefinition(const RigidBodyDescription &a,
                    const RigidBodyDescription &b) {
	return a.object == b.object && a.collider == b.collider &&
	       a.rigidBody == b.rigidBody &&
	       a.transform.scale.x == b.transform.scale.x &&
	       a.transform.scale.y == b.transform.scale.y &&
	       a.transform.scale.z == b.transform.scale.z;
}

bool SameDefinitions(const std::map<SceneObjectId, RigidBodyDescription> &previous,
                     const std::vector<RigidBodyDescription> &current) {
	return previous.size() == current.size() &&
	       std::ranges::all_of(current, [&](const auto &body) {
		       const auto found = previous.find(body.object);
		       return found != previous.end() && SameDefinition(found->second, body);
	       });
}

/// <summary>
/// 親子変換の往復による微小誤差だけで、静止中の剛体を起こさない
/// </summary>
bool SamePose(const Transform &a, const Transform &b) {
	const auto &x = a.translation, &y = b.translation;
	const double dot = double(a.rotation.x) * b.rotation.x +
	                   double(a.rotation.y) * b.rotation.y +
	                   double(a.rotation.z) * b.rotation.z +
	                   double(a.rotation.w) * b.rotation.w;
	return std::abs(x.x - y.x) < .00001f && std::abs(x.y - y.y) < .00001f &&
	       std::abs(x.z - y.z) < .00001f &&
	       std::abs(std::abs(dot) - 1) < .00001;
}

bool SynchronizeBodyPose(RigidBodyWorld &world, const RigidBodyDescription &body,
                         std::string &error) {
	const auto state = world.GetState(body.object);
	return state && (SamePose(state->transform, body.transform) ||
	                 world.Teleport(body.object, body.transform, error));
}

void PreserveDynamicBodyState(
    const RigidBodyWorld &world,
    const std::map<SceneObjectId, RigidBodyDescription> &previous,
    std::vector<RigidBodyDescription> &descriptions) {
	for (auto &d : descriptions) {
		const auto old = previous.find(d.object);
		const auto state = world.GetState(d.object);
		if (state && old != previous.end() &&
		    old->second.rigidBody &&
		    old->second.rigidBody->enabled && d.rigidBody &&
		    d.rigidBody->enabled && !d.rigidBody->isKinematic &&
		    !old->second.rigidBody->isKinematic) {
			d.rigidBody->linearVelocity = state->linearVelocity;
			d.rigidBody->angularVelocity = state->angularVelocity;
			d.startSleeping = !state->active;
		}
	}
}

bool ApplyScenePoses(RigidBodyWorld &world,
                     const std::vector<RigidBodyDescription> &bodies,
                     const std::set<SceneObjectId> &driven, float duration,
                     std::string &error) {
	for (const auto &body : bodies) {
		if (driven.contains(body.object)) {
			if (!world.MoveKinematic(body.object, body.transform, duration, error))
				return false;
		} else if ((!body.rigidBody || !body.rigidBody->enabled) &&
		           !SynchronizeBodyPose(world, body, error)) {
			return false;
		}
	}
	return true;
}

struct SceneBodies {
	std::vector<RigidBodyDescription> descriptions;
	std::set<SceneObjectId> driven;
};

void ValidateRigidBodyWorldScale(
    const Scene &scene, SceneObjectId id, const SceneObject &object,
    const SceneHierarchy::WorldTransforms &transforms) {
	// 非一様な親の下で回転すると、ローカルSRTでは剛体の姿勢を保てない。
	for (auto parent = object.GetParentId(); parent;
	     parent = scene.FindObject(parent)->GetParentId()) {
		const auto &scale = scene.FindObject(parent)->transform.scale;
		const float largest = (std::max)({scale.x, scale.y, scale.z});
		if (scale.x <= 0 || scale.y <= 0 || scale.z <= 0 ||
		    std::abs(scale.x - scale.y) > largest * .00001f ||
		    std::abs(scale.x - scale.z) > largest * .00001f)
			throw std::runtime_error(
			    "Rigid Body requires positive uniform scale on ancestors; "
			    "use its own Transform for non-uniform dimensions.");
	}
	Transform pose;
	if (!TransformUtils::TryFromWorldMatrix(transforms.at(id).matrix,
	                                        pose) ||
	    pose.scale.x <= 0 || pose.scale.y <= 0 || pose.scale.z <= 0)
		throw std::runtime_error(
		    "Rigid Body requires a positive world scale without shear.");
}

bool ValidateRigidBodies(const Scene &scene, const SceneActivity::States &active,
                         const SceneHierarchy::WorldTransforms &transforms,
                         SceneObjectId &invalid) {
	bool enabled = false;

	for (const auto &[id, o] : scene.GetObjects()) {
		if (!active.at(id) || !o.rigidBody)
			continue;
		invalid = id;
		if (!o.rigidBody->IsValid())
			throw std::runtime_error("Rigid Body settings are invalid.");
		if (!o.HasEnabledRigidBody())
			continue;
		enabled = true;
		if (!o.collider || o.collider->isTrigger)
			throw std::runtime_error("Rigid Body requires a non-Trigger "
			                         "Collider on the same object.");
		if (o.character || o.followCamera ||
		    ((o.motionPath || o.transformAnimation) &&
		     !o.rigidBody->isKinematic))
			throw std::runtime_error(
			    "Rigid Body cannot share an object with Character Controller "
			    "or Follow Camera; Motion Path and Transform Animation require "
			    "Is Kinematic.");
		ValidateRigidBodyWorldScale(scene, id, o, transforms);
	}
	return enabled;
}

struct ColliderHierarchy {
	bool drivenByMotion{};
	bool belowCharacter = false;
	bool belowRigidBody = false;
};

ColliderHierarchy InspectColliderHierarchy(const Scene &scene, const SceneObject &object) {
	ColliderHierarchy result{bool(object.motionPath) || bool(object.transformAnimation)};
	for (auto parent = object.GetParentId(); parent;) {
		const auto &ancestor = *scene.FindObject(parent);
		result.drivenByMotion |= bool(ancestor.motionPath) ||
		                         bool(ancestor.transformAnimation) ||
		                         bool(ancestor.followCamera);
		result.belowCharacter |= bool(ancestor.character);
		result.belowRigidBody |= ancestor.HasEnabledRigidBody();
		parent = ancestor.GetParentId();
	}
	return result;
}

RigidBodyDescription DescribeCollider(SceneObjectId id, const SceneObject &o,
                                      const DirectX::XMFLOAT4X4 &matrix) {
	RigidBodyDescription d;
	d.object = id;
	d.collider = *o.collider;
	d.rigidBody = o.rigidBody;
	const bool decomposed = TransformUtils::TryFromWorldMatrix(
	    matrix, d.transform);
	if (d.collider.shape != Collider::Shape::BOX) {
		AxisAlignedBox bounds;
		if (!decomposed ||
		    !ColliderUtils::GetWorldBounds(
		        *o.collider, matrix, bounds))
			throw std::runtime_error("Round Collider requires uniform "
			                         "world scale without shear.");
		auto &scale = d.transform.scale;
		d.collider.center.x *= scale.x < 0 ? -1.f : 1.f;
		d.collider.center.y *= scale.y < 0 ? -1.f : 1.f;
		d.collider.center.z *= scale.z < 0 ? -1.f : 1.f;
		scale = {std::abs(scale.x), std::abs(scale.x), std::abs(scale.x)};
	}

	if ((o.character && d.collider.shape == Collider::Shape::BOX) ||
	    !decomposed || d.transform.scale.x <= 0 ||
	    d.transform.scale.y <= 0 || d.transform.scale.z <= 0) {
		AxisAlignedBox bounds;
		if (!ColliderUtils::GetWorldBounds(
		        *o.collider, matrix, bounds))
			throw std::runtime_error(
			    "Physics collider cannot be represented in world space.");
		d.transform = {};
		d.transform.translation = {
		    (bounds.minimum.x + bounds.maximum.x) * .5f,
		    (bounds.minimum.y + bounds.maximum.y) * .5f,
		    (bounds.minimum.z + bounds.maximum.z) * .5f};
		d.collider.center = {};
		d.collider.halfExtents = {
		    (bounds.maximum.x - bounds.minimum.x) * .5f,
		    (bounds.maximum.y - bounds.minimum.y) * .5f,
		    (bounds.maximum.z - bounds.minimum.z) * .5f};
	}
	return d;
}

/// 有効な剛体と同じワールドで衝突する固体を集め、姿勢を外部から受け取る物体を記録する。
bool IsSceneDriven(bool character, bool drivenByMotion,
                   const std::optional<RigidBodySettings> &body) {
	return character || (drivenByMotion && (!body || !body->enabled || body->isKinematic));
}

SceneBodies CollectSceneBodies(const Scene &scene, const SceneActivity::States &active,
                               const SceneHierarchy::WorldTransforms &transforms,
                               SceneObjectId &invalid) {

	if (!ValidateRigidBodies(scene, active, transforms, invalid)) {
		invalid = 0;
		return {};
	}

	SceneBodies result;
	for (const auto &[id, o] : scene.GetObjects()) {
		if (!active.at(id) || !o.collider || o.collider->isTrigger)
			continue;
		invalid = id;
		const auto hierarchy = InspectColliderHierarchy(scene, o);
		const bool character = bool(o.character);
		if (hierarchy.belowCharacter)
			continue;
		if (hierarchy.belowRigidBody && !o.HasEnabledRigidBody())
			throw std::runtime_error(
			    "A solid Collider below a Rigid Body needs its own Rigid Body; "
			    "compound colliders are not supported yet.");
		auto d = DescribeCollider(id, o, transforms.at(id).matrix);
		if (IsSceneDriven(character, hierarchy.drivenByMotion, d.rigidBody)) {
			if (!d.rigidBody)
				d.rigidBody = RigidBodySettings{};
			d.rigidBody->enabled = true;
			d.rigidBody->isKinematic = true;
			d.rigidBody->linearVelocity = {};
			d.rigidBody->angularVelocity = {};
			result.driven.insert(id);
		}

		result.descriptions.push_back(d);
	}

	if (result.descriptions.size() > RigidBodyWorld::kMaximumBodies)
		throw std::runtime_error(
		    "A scene with Rigid Body supports at most 1024 solid Colliders.");
	invalid = 0;
	return result;
}

SceneBodies CollectSceneBodies(const Scene &scene, SceneObjectId &invalid) {
	SceneActivity::States active;
	SceneHierarchy::WorldTransforms transforms;
	if (!SceneActivity::BuildStatesAndWorldTransforms(scene, active, transforms))
		throw std::runtime_error(
		    "Rigid Body hierarchy or world transform is invalid.");
	return CollectSceneBodies(scene, active, transforms, invalid);
}

bool ValidateBodies(auto collect, std::string &error, SceneObjectId *invalidObject) {
	SceneObjectId invalid = 0;
	if (invalidObject)
		*invalidObject = 0;
	try {
		collect(invalid);
		error.clear();
		return true;
	} catch (const std::exception &exception) {
		if (invalidObject)
			*invalidObject = invalid;
		error = std::format("Rigid Body ID {}: {}", invalid, exception.what());
		return false;
	}
}

} // namespace

bool ScenePhysics::Validate(const Scene &scene, std::string &error,
                            SceneObjectId *invalidObject) {
	return ValidateBodies([&](SceneObjectId &invalid) {
		CollectSceneBodies(scene, invalid);
	}, error, invalidObject);
}

bool ScenePhysics::Validate(const Scene &scene, const SceneActivity::States &active,
                            const SceneHierarchy::WorldTransforms &transforms,
                            std::string &error, SceneObjectId *invalidObject) {
	return ValidateBodies([&](SceneObjectId &invalid) {
		CollectSceneBodies(scene, active, transforms, invalid);
	}, error, invalidObject);
}

bool ScenePhysics::Configure(const Scene &scene, bool preserve,
                             std::string &error, SceneObjectId *invalidObject) {
	SceneObjectId invalid = 0;
	if (invalidObject)
		*invalidObject = 0;
	try {
		auto [descriptions, driven] = CollectSceneBodies(scene, invalid);
		ScenePhysics next{gravity_};

		if (descriptions.empty()) {
			*this = std::move(next);
			error.clear();
			return true;
		}

		for (const auto &d : descriptions)
			next.definitions_.emplace(d.object, d);
		next.driven_ = std::move(driven);
		const bool same = preserve && world_ && SameDefinitions(definitions_, descriptions);
		if (same) {
			next.world_ = world_;

			const auto failed = std::ranges::find_if(descriptions, [&](const auto &body) {
				return !SynchronizeBodyPose(*next.world_, body, error);
			});
			if (failed != descriptions.end()) {
				if (invalidObject)
					*invalidObject = failed->object;
				return false;
			}
		} else {
			if (preserve && world_)
				PreserveDynamicBodyState(*world_, definitions_, descriptions);
			next.world_.emplace();
			if (!next.world_->Rebuild(descriptions, error, invalidObject, gravity_))
				return false;
		}

		*this = std::move(next);
		error.clear();
		return true;
	} catch (const std::exception &exception) {
		if (invalidObject)
			*invalidObject = invalid;
		error = std::format("Rigid Body ID {}: {}", invalid, exception.what());
		return false;
	}
}

bool ScenePhysics::ApplyBodyPose(Scene &scene, SceneObjectId id) const {
	const auto state = world_ ? world_->GetState(id) : std::nullopt;
	return state && SceneHierarchy::SetWorldPose(
	                    scene, id, state->transform.translation,
	                    state->transform.rotation);
}

namespace {
void WriteBodyPosesToScene(const ScenePhysics &physics, Scene &scene) {
	std::vector<SceneObjectId> order;
	if (!SceneHierarchy::GetEvaluationOrder(scene, order))
		throw std::runtime_error("Rigid Body hierarchy is invalid.");
	for (auto id : order) {
		const auto *o = scene.FindObject(id);
		if (!o->HasEnabledRigidBody() ||
		    !SceneActivity::IsActive(scene, id))
			continue;
		if (!physics.ApplyBodyPose(scene, id))
			throw std::runtime_error(
			    "Rigid Body pose cannot be represented in the parent "
			    "hierarchy.");
	}
}
}

bool ScenePhysics::Advance(Scene &scene, float seconds, std::string &error) {
	try {
		if (!std::isfinite(seconds) || seconds < 0)
			throw std::runtime_error(
			    "Physics time must be finite and non-negative.");
		if (!world_ || seconds < .000001f) {
			error.clear();
			return true;
		}

		auto next = *this;
		SceneObjectId invalid = 0;
		const auto [current, driven] = CollectSceneBodies(scene, invalid);

		// 拡縮で形状が変わったときだけ作り直す。姿勢だけの変更はMoveKinematicで速度を持たせる。
		const bool same = SameDefinitions(next.definitions_, current);
		if (!same && !next.Configure(scene, true, error))
			return false;
		const float duration =
		    (std::min)(seconds, RigidBodyWorld::kMaximumFrameSeconds);
		if (!ApplyScenePoses(*next.world_, current, driven, duration, error) ||
		    !next.world_->Update(duration, error))
			return false;
		WriteBodyPosesToScene(next, scene);

		*this = std::move(next);
		error.clear();
		return true;
	} catch (const std::exception &exception) {
		error = exception.what();
		return false;
	}
}

bool ScenePhysics::SetLinearVelocity(SceneObjectId id,
                                     const DirectX::XMFLOAT3 &velocity,
                                     std::string &error) {
	if (!world_ || driven_.contains(id)) {
		error = "Velocity requires a physical runtime and cannot override "
		        "Motion Path.";
		return false;
	}

	return world_->SetLinearVelocity(id, velocity, error);
}

bool ScenePhysics::SetAngularVelocity(SceneObjectId id,
                                      const DirectX::XMFLOAT3 &velocity,
                                      std::string &error) {
	if (!world_ || driven_.contains(id)) {
		error = "Angular velocity requires a physical runtime and cannot "
		        "override Motion Path.";
		return false;
	}

	return world_->SetAngularVelocity(id, velocity, error);
}

bool ScenePhysics::AddImpulse(SceneObjectId id,
                              const DirectX::XMFLOAT3 &impulse,
                              std::string &error) {
	if (!world_) {
		error = "Impulse requires a physical runtime.";
		return false;
	}

	return world_->AddImpulse(id, impulse, error);
}
