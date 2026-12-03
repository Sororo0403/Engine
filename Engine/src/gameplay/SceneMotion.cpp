#include "gameplay/SceneMotion.h"

#include "gameplay/CharacterController.h"
#include "physics/ColliderUtils.h"
#include "physics/CollisionWorld.h"
#include "physics/TriggerWorld.h"
#include "scene/Scene.h"
#include "scene/SceneActivity.h"
#include "scene/SceneHierarchy.h"
#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <optional>
#include <set>
#include <span>
#include <vector>

namespace {
/// <summary>
/// ワールド位置の差を求める
/// </summary>
/// <param name="a">移動後</param>
/// <param name="b">移動前</param>
/// <returns>移動量</returns>
DirectX::XMFLOAT3 Difference(const DirectX::XMFLOAT3 &a,
                             const DirectX::XMFLOAT3 &b) {
	return {a.x - b.x, a.y - b.y, a.z - b.z};
}

/// <summary>
/// 動かす枝の固体が、移動前の位置から障害物を通過しないか調べる
/// </summary>
/// <param name="before">移動前のシーン</param>
/// <param name="after">移動後の候補</param>
/// <param name="branch">今回動かす枝</param>
/// <param name="characterBranch">固体の移動処理から除くキャラクターの枝</param>
/// <param name="obstacles">今回の枝と、運ぶキャラクターを除いた衝突ワールド</param>
/// <param name="blocked">成功時に設定する衝突による停止</param>
/// <returns>true:検索成功 false:無効な形状・階層</returns>
bool CheckBranch(const Scene &before, const Scene &after,
                 std::span<const SceneObjectId> branch,
                 std::span<const SceneObjectId> characterBranch,
                 const CollisionWorld &obstacles, bool &blocked) {
	blocked = false;

	for (auto id : branch) {
		const auto &object = *before.FindObject(id);
		if (object.rigidBody && object.rigidBody->enabled &&
		    !object.rigidBody->isKinematic)
			continue;
		if (!object.collider || object.collider->isTrigger ||
		    !SceneActivity::IsActive(before, id) ||
		    std::ranges::find(characterBranch, id) != characterBranch.end())
			continue;
		SceneWorldTransform oldPose, newPose;
		if (!SceneHierarchy::GetWorldTransform(before, id, oldPose) ||
		    !SceneHierarchy::GetWorldTransform(after, id, newPose))
			return false;
		CollisionSweepResult hit;
		if (!obstacles.Sweep(
		        *object.collider, oldPose.matrix,
		        Difference(newPose.GetPosition(), oldPose.GetPosition()), hit))
			return false;
		if (hit.objectId && hit.fraction < 1.0) {
			blocked = true;
			return true;
		}
	}

	return true;
}

/// <summary>
/// 足元の面から小さな離隔を保ち、丸め誤差による乗客と床の食い込みを防ぐ
/// </summary>
/// <param name="scene">乗客を移した候補</param>
/// <param name="character">キャラクターのID</param>
/// <param name="ground">足元の固体ID</param>
/// <param name="pose">成功時に更新する乗客のワールド姿勢</param>
/// <returns>true:配置成功 false:形状や階層が無効、または離隔を表現できない</returns>
bool SeparatePassenger(Scene &scene, SceneObjectId character,
                       SceneObjectId ground, SceneWorldTransform &pose) {
	constexpr float clearance = 0.0002f;
	SceneWorldTransform floorPose;
	AxisAlignedBox floor;
	if (!SceneHierarchy::GetWorldTransform(scene, ground, floorPose) ||
	    !ColliderUtils::GetWorldBounds(*scene.FindObject(ground)->collider,
	                                   floorPose.matrix, floor))
		return false;
	for (int attempt = 0; attempt < 4; ++attempt) {
		AxisAlignedBox body;
		if (!ColliderUtils::GetWorldBounds(
		        *scene.FindObject(character)->collider, pose.matrix, body))
			return false;
		const double gap = double(body.minimum.y) - double(floor.maximum.y);
		if (gap >= clearance)
			return true;
		auto position = pose.GetPosition();
		position.y =
		    (std::max)(float(double(position.y) + double(clearance) - gap),
		               std::nextafter(
		                   position.y,
		                   (std::numeric_limits<float>::infinity)()));
		if (!SceneHierarchy::SetWorldPosition(scene, character, position) ||
		    !SceneHierarchy::GetWorldTransform(scene, character, pose))
			return false;
	}

	return false;
}

bool FollowGround(const Scene &scene, Scene &candidate, SceneObjectId character,
                  SceneObjectId ground, const SceneWorldTransform &beforePose,
                  SceneWorldTransform &afterPose) {
	SceneWorldTransform oldGround, newGround;
	if (!SceneHierarchy::GetWorldTransform(scene, ground,
	                                       oldGround) ||
	    !SceneHierarchy::GetWorldTransform(candidate, ground,
	                                       newGround))
		return false;
	const auto delta = Difference(newGround.GetPosition(),
	                              oldGround.GetPosition());
	const auto old = beforePose.GetPosition();
	if (!SceneHierarchy::SetWorldPosition(candidate, character,
	                                      {old.x + delta.x,
	                                       old.y + delta.y,
	                                       old.z + delta.z}) ||
	    !SceneHierarchy::GetWorldTransform(candidate, character,
	                                       afterPose))
		return false;
	return true;
}

bool SweepPassenger(const CollisionWorld &obstacles, const Collider &collider,
                    const SceneWorldTransform &beforePose,
                    const SceneWorldTransform &afterPose, bool &blocked) {
	CollisionSweepResult hit;
	if (!obstacles.Sweep(collider, beforePose.matrix,
	                     Difference(afterPose.GetPosition(),
	                                beforePose.GetPosition()),
	                     hit))
		return false;
	blocked = hit.objectId && hit.fraction < 1.0;
	return true;
}

bool MovePassengers(
    const Scene &scene, Scene &candidate,
    const std::map<SceneObjectId, CharacterController> &controllers,
    const std::map<SceneObjectId, SceneObjectId> &carried,
    const std::vector<SceneObjectId> &branch, const CollisionWorld &obstacles,
    bool &blocked) {
	for (const auto &[character, passenger] : controllers) {
		const auto carriedEntry = carried.find(character);
		const bool riding = carriedEntry != carried.end();
		const auto ground = riding ? carriedEntry->second : 0;
		SceneWorldTransform beforePose, afterPose;
		if (!SceneHierarchy::GetWorldTransform(scene, character,
		                                       beforePose) ||
		    !SceneHierarchy::GetWorldTransform(candidate, character,
		                                       afterPose))
			return false;
		const bool followsGround = riding && ground &&
		    std::ranges::find(branch, ground) != branch.end();
		if (followsGround && !FollowGround(scene, candidate, character, ground,
		                                   beforePose, afterPose))
			return false;

		const auto &collider = *scene.FindObject(character)->collider;
		if (followsGround &&
		    collider.shape == Collider::Shape::BOX &&
		    !SeparatePassenger(candidate, character, ground, afterPose)) {
			blocked = true;
			break;
		}
		if (!riding)
			continue;
		if (!SweepPassenger(obstacles, collider, beforePose, afterPose, blocked))
			return false;
		if (blocked)
			break;
	}
	return true;
}

bool SynchronizePassengers(
    const Scene &candidate, std::map<SceneObjectId, CharacterController> &passengers,
    const std::map<SceneObjectId, std::vector<SceneObjectId>> &characterBranches,
    bool &blocked) {
	for (auto &[character, passenger] : passengers) {
		CollisionWorld finalWorld;
		SceneWorldTransform pose;
		if (!finalWorld.Rebuild(candidate, characterBranches.at(character)) ||
		    !SceneHierarchy::GetWorldTransform(candidate, character, pose))
			return false;
		if (!passenger.SynchronizeWorldMatrix(pose.matrix, finalWorld) ||
		    !passenger.RefreshContacts(finalWorld)) {
			blocked = true;
			break;
		}
	}
	return true;
}

bool CollectCarriedBranches(
    const Scene &scene, const std::map<SceneObjectId, CharacterController> &controllers,
    const std::map<SceneObjectId, std::vector<SceneObjectId>> &characterBranches,
    const std::vector<SceneObjectId> &branch,
    std::map<SceneObjectId, SceneObjectId> &carried,
    std::vector<SceneObjectId> &ignored, std::vector<SceneObjectId> &movingBranches) {
	const auto inBranch = [&](SceneObjectId object) {
		return std::ranges::find(branch, object) != branch.end();
	};
	for (const auto &[character, controller] : controllers) {
		const auto &characterBranch = characterBranches.at(character);
		SceneObjectId ground = 0;
		if (controller.IsGrounded()) {
			CollisionWorld oldWorld;
			if (!oldWorld.Rebuild(scene, characterBranch) ||
			    !controller.FindGroundObject(oldWorld, ground))
				return false;
		}
		if (!inBranch(character) && (!ground || !inBranch(ground)))
			continue;
		carried.emplace(character, ground);
		ignored.insert(ignored.end(), characterBranch.begin(), characterBranch.end());
		movingBranches.insert(movingBranches.end(), characterBranch.begin(), characterBranch.end());
	}
	// 動的な箱は剛体ワールド側で移動床から力を受ける。
	for (const auto &[bodyId, body] : scene.GetObjects())
		if (body.rigidBody && body.rigidBody->enabled &&
		    !body.rigidBody->isKinematic)
			ignored.push_back(bodyId);
	return true;
}

enum class MoveResult { MOVED, BLOCKED, FAILED };

MoveResult MoveAlongPath(
    Scene &scene, SceneObjectId id, const DirectX::XMFLOAT3 &position,
    std::map<SceneObjectId, CharacterController> &controllers,
    const std::map<SceneObjectId, std::vector<SceneObjectId>> &characterBranches,
    TriggerWorld *triggers, std::vector<TriggerEvent> *events) {
	Scene candidate;
	candidate.CopyFrom(scene);
	candidate.FindObject(id)->transform.translation = position;
	std::vector<SceneObjectId> branch;
	if (!SceneHierarchy::GetSubtree(scene, id, branch))
		return MoveResult::FAILED;
	std::map<SceneObjectId, SceneObjectId> carried;
	auto ignored = branch;
	std::vector<SceneObjectId> movingBranches;
	if (!CollectCarriedBranches(scene, controllers, characterBranches, branch,
	                            carried, ignored, movingBranches))
		return MoveResult::FAILED;
	CollisionWorld obstacles;
	if (!obstacles.Rebuild(scene, ignored))
		return MoveResult::FAILED;
	bool blocked = false;
	if (!CheckBranch(scene, candidate, branch, movingBranches,
	                 obstacles, blocked))
		return MoveResult::FAILED;
	if (blocked)
		return MoveResult::BLOCKED;
	auto passengers = controllers;

	if (!MovePassengers(scene, candidate, controllers, carried, branch,
	                    obstacles, blocked))
		return MoveResult::FAILED;
	if (blocked)
		return MoveResult::BLOCKED;

	if (!SynchronizePassengers(candidate, passengers, characterBranches, blocked))
		return MoveResult::FAILED;

	if (blocked)
		return MoveResult::BLOCKED;

	if (triggers) {
		if (!triggers->Update(candidate))
			return MoveResult::FAILED;
		std::ranges::copy_if(triggers->GetEvents(), std::back_inserter(*events),
		                     &TriggerEvent::IsContactChange);
	}

	scene.AdoptValidated(candidate);
	controllers.swap(passengers);
	return MoveResult::MOVED;
}
} // namespace

bool SceneMotion::Configure(const Scene &scene, bool preserve) {
	std::map<SceneObjectId, State> candidate;

	for (const auto &[id, object] : scene.GetObjects()) {
		if (!object.motionPath)
			continue;
		if (!object.motionPath->IsValid()) {
			if (SceneActivity::IsActive(scene, id))
				return false;
			continue;
		}

		State state{object.transform.translation, 0,
		            object.motionPath->playOnStart ? Playback::FORWARD
		                                           : Playback::PAUSE};
		if (const auto found = states_.find(id);
		    preserve && found != states_.end()) {
			state = found->second;
			DirectX::XMFLOAT3 offset;
			if (!object.motionPath->Sample(state.seconds, offset))
				return false;
			state.origin = Difference(object.transform.translation, offset);
		}
		candidate.emplace(id, state);
	}

	states_.swap(candidate);
	return true;
}

bool SceneMotion::SetPlayback(SceneObjectId id, Playback playback) {
	const auto state = states_.find(id);
	if (state == states_.end())
		return false;
	state->second.playback = playback;
	return true;
}

bool SceneMotion::CollectMovingPaths(const Scene &scene,
                                     const std::vector<SceneObjectId> &order,
                                     std::vector<MovingPath> &movingPaths) {
	for (const auto id : order) {
		const auto found = states_.find(id);
		if (found == states_.end() || found->second.playback == Playback::PAUSE ||
		    !SceneActivity::IsActive(scene, id))
			continue;
		const auto *object = scene.FindObject(id);
		const auto duration = object->motionPath ? object->motionPath->GetDuration() : 0.0;
		if (duration == 0)
			return false;
		movingPaths.push_back({id, found->second, duration});
	}
	return true;
}

double SceneMotion::LimitStepAtBoundary(const Scene &scene,
                                        const std::vector<MovingPath> &movingPaths,
                                        double step) {
	// 曲がり角や往復端で移動を区切り、角を横切る近道を作らない。
	for (const auto &moving : movingPaths) {
		const auto &state = moving.state;
		if (state.playback == Playback::PAUSE)
			continue;
		const auto &path = *scene.FindObject(moving.id)->motionPath;
		const double boundary = path.GetTimeToBoundary(
		    state.seconds, state.playback == Playback::REVERSE);
		if (boundary > 1e-10)
			step = (std::min)(step, boundary);
	}
	return step;
}

void SceneMotion::AdvanceCursor(const MotionPathComponent &settings, State &state,
                                double duration, double step) {
	const bool reverse = state.playback == Playback::REVERSE;
	const double nextTime = state.seconds + (reverse ? -step : step);

	if (settings.mode == MotionPathComponent::Mode::ONCE) {
		state.seconds = (std::clamp)(nextTime, 0., duration);
		if (reverse ? state.seconds == 0 : state.seconds == duration)
			state.playback = Playback::PAUSE;
	} else {
		state.seconds = std::fmod(nextTime, duration);
		if (state.seconds < 0)
			state.seconds += duration;
	}
}

bool SceneMotion::AdvanceStep(
    Scene &scene, const std::vector<MovingPath> &movingPaths, double step,
    std::map<SceneObjectId, CharacterController> &controllers,
    const std::map<SceneObjectId, std::vector<SceneObjectId>> &characterBranches,
    TriggerWorld *triggers, std::vector<TriggerEvent> *events) {
	for (const auto &[id, savedState, duration] : movingPaths) {
		if (savedState.playback == Playback::PAUSE)
			continue;
		const auto &settings = *scene.FindObject(id)->motionPath;
		auto state = savedState;
		AdvanceCursor(settings, state, duration, step);

		DirectX::XMFLOAT3 offset;
		if (!settings.Sample(state.seconds, offset))
			return false;
		const DirectX::XMFLOAT3 position{state.origin.x + offset.x,
		                                 state.origin.y + offset.y,
		                                 state.origin.z + offset.z};
		const auto current = scene.FindObject(id)->transform.translation;

		if (position.x == current.x && position.y == current.y &&
		    position.z == current.z) {
			savedState = state;
			continue;
		}

		const auto moved = MoveAlongPath(scene, id, position, controllers,
		                                 characterBranches, triggers, events);
		if (moved == MoveResult::FAILED)
			return false;
		if (moved == MoveResult::BLOCKED)
			continue;
		savedState = state;
	}
	return true;
}

bool SceneMotion::Advance(Scene &scene, float seconds,
                          std::map<SceneObjectId, CharacterController> &controllers,
                          TriggerWorld *triggers,
                          std::vector<TriggerEvent> *events) {
	if (!std::isfinite(seconds) || seconds < 0 ||
	    bool(triggers) != bool(events))
		return false;
	if (seconds == 0 || states_.empty())
		return true;
	std::vector<SceneObjectId> order;
	if (!SceneHierarchy::GetEvaluationOrder(scene, order))
		return false;
	std::vector<MovingPath> movingPaths;
	if (!CollectMovingPaths(scene, order, movingPaths))
		return false;
	std::map<SceneObjectId, std::vector<SceneObjectId>> characterBranches;
	for (const auto &[id, controller] : controllers)
		if (!SceneHierarchy::GetSubtree(scene, id, characterBranches[id]))
			return false;
	double remaining = (std::min)(seconds, kMaximumFrameSeconds);

	while (remaining > 0) {
		double step = (std::min)(remaining, kMaximumStep);
		step = LimitStepAtBoundary(scene, movingPaths, step);

		if (!AdvanceStep(scene, movingPaths, step, controllers, characterBranches,
		                 triggers, events))
			return false;

		remaining = (std::max)(0.0, remaining - step);
	}

	return true;
}
