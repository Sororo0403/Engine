#include "gameplay/SceneCameraUtils.h"

#include "gameplay/FollowCameraOrbit.h"
#include "gameplay/FollowCameraSettings.h"
#include "graphics/camera/Camera.h"
#include "math/MathUtils.h"
#include "math/TransformUtils.h"
#include "physics/CollisionWorld.h"
#include "scene/Scene.h"
#include "scene/SceneActivity.h"
#include "scene/SceneHierarchy.h"
#include <algorithm>
#include <cmath>
#include <exception>
#include <format>
#include <limits>
#include <map>
#include <set>
#include <span>
#include <string_view>
#include <utility>

/// <summary>
/// 追従対象からカメラ位置と注視点を計算する
/// </summary>
/// <param name="target">対象位置</param>
/// <param name="settings">カメラ設定</param>
/// <returns>ワールド座標のカメラ姿勢</returns>
CameraPose
SceneCameraUtils::MakeFollowPose(const DirectX::XMFLOAT3 &target,
                                 const FollowCameraSettings &settings) {
	if (settings.orbit.enabled) {
		FollowCameraOrbit orbit;

		if (orbit.Initialize(settings)) {
			return orbit.MakePose(target, settings);
		}
	}

	CameraPose result;
	result.position = {target.x + settings.offset.x,
	                   target.y + settings.offset.y,
	                   target.z + settings.offset.z};
	result.target = {target.x + settings.lookOffset.x,
	                 target.y + settings.lookOffset.y,
	                 target.z + settings.lookOffset.z};
	return result;
}

bool SceneCameraUtils::FollowObstacleCache::InitializeObstacleIndex() {
	if (active_.empty()) {
		if (!SceneActivity::BuildStates(scene_, active_))
			return false;

		for (const auto &[id, object] : scene_.GetObjects()) {
			if (!object.collider || !active_.at(id))
				continue;
			if (object.character || object.followCamera) {
				ignored_.push_back(id);
				continue;
			}

			// カメラやキャラクター自身を除外しても、子のColliderは移動に追従する。
			for (auto ancestor = id;
			     ancestor && obstacleAncestors_.insert(ancestor).second;
			     ancestor = scene_.FindObject(ancestor)->GetParentId()) {
			}
		}
	}
	return true;
}

const CollisionWorld *
SceneCameraUtils::FollowObstacleCache::GetWorld(SceneObjectId target) {
	if (!InitializeObstacleIndex())
		return nullptr;

	const auto *object = scene_.FindObject(target);
	if (!object || !object->collider || !active_.at(target) ||
	    object->character || object->followCamera) {
		target = 0;
	}

	const auto found = worlds_.find(target);
	if (found != worlds_.end())
		return &found->second;

	if (transforms_.empty() &&
	    !SceneHierarchy::BuildWorldTransforms(scene_, transforms_)) {
		return nullptr;
	}

	std::span<const SceneObjectId> ignored = ignored_;
	std::vector<SceneObjectId> ignoredWithTarget;
	if (target) {
		ignoredWithTarget = ignored_;
		ignoredWithTarget.push_back(target);
		ignored = ignoredWithTarget;
	}
	CollisionWorld world;
	if (!world.Rebuild(scene_, transforms_, active_, ignored))
		return nullptr;

	return &worlds_.emplace(target, std::move(world)).first->second;
}

void SceneCameraUtils::FollowObstacleCache::TransformChanged(SceneObjectId id) {
	if (obstacleAncestors_.contains(id)) {
		transforms_.clear();
		worlds_.clear();
	}
}

bool SceneCameraUtils::FollowObstacleCache::AvoidObstacles(SceneObjectId id,
                                                          CameraPose &pose) {
	const auto *object = scene_.FindObject(id);

	if (!object || !object->camera || !object->followCamera ||
	    !object->followCamera->IsValid()) {
		return false;
	}

	const auto &settings = *object->followCamera;

	if (!settings.avoidObstacles) {
		return true;
	}

	if (!Camera::IsValidPose(pose)) {
		return false;
	}

	const auto *world = GetWorld(settings.target);
	if (!world) {
		return false;
	}

	const float radius = settings.clearance;
	const auto boxAt = [radius](const DirectX::XMFLOAT3 &point) {
		return AxisAlignedBox{
		    {point.x - radius, point.y - radius, point.z - radius},
		    {point.x + radius, point.y + radius, point.z + radius}};
	};
	const DirectX::XMFLOAT3 movement{pose.position.x - pose.target.x,
	                                 pose.position.y - pose.target.y,
	                                 pose.position.z - pose.target.z};
	CollisionSweepResult hit;

	if (!world->Sweep(boxAt(pose.target), movement, hit)) {
		return false;
	}

	if (!hit.objectId) {
		return true;
	}

	const double distance =
	    std::hypot(double(movement.x), double(movement.y), double(movement.z));
	if (distance == 0 || hit.fraction <= 0) {
		return false;
	}

	const double magnitude = (std::max)({std::abs(double(pose.position.x)),
	                                     std::abs(double(pose.position.y)),
	                                     std::abs(double(pose.position.z))});
	const double skin =
	    (std::max)(FollowCameraSettings::kCollisionSkinWidth,
	               magnitude * std::numeric_limits<float>::epsilon() * 4);
	const double fraction = (std::max)(0.0, hit.fraction - skin / distance);
	auto adjusted = pose;
	adjusted.position = {
	    static_cast<float>(pose.target.x + movement.x * fraction),
	    static_cast<float>(pose.target.y + movement.y * fraction),
	    static_cast<float>(pose.target.z + movement.z * fraction)};
	if (!world->CanPlace(boxAt(adjusted.position)) ||
	    !Camera::IsValidPose(adjusted)) {
		return false;
	}

	pose = adjusted;
	return true;
}

bool SceneCameraUtils::GetWorldPose(const Scene &scene, SceneObjectId id,
                                    CameraPose &pose) {
	SceneWorldTransform transform;
	if (!SceneHierarchy::GetWorldTransform(scene, id, transform)) {
		return false;
	}
	pose = FromWorldTransform(transform);
	return true;
}

SceneObjectId SceneCameraUtils::FindPrimary(const Scene &scene) {
	for (const auto &[id, object] : scene.GetObjects())
		if (object.camera && object.camera->primary &&
		    SceneActivity::IsActive(scene, id))
			return id;
	return 0;
}

bool SceneCameraUtils::IsActiveCamera(const Scene &scene, SceneObjectId id) {
	const auto *object = scene.FindObject(id);
	return object && object->camera && SceneActivity::IsActive(scene, id);
}

bool SceneCameraUtils::SetPrimary(Scene &scene, SceneObjectId id) {
	if (id && !IsActiveCamera(scene, id))
		return false;
	for (const auto &[candidate, object] : scene.GetObjects())
		if (object.camera)
			scene.FindObject(candidate)->camera->primary = candidate == id;
	return true;
}

CameraPose SceneCameraUtils::FromTransform(const Transform &transform) {
	using namespace DirectX;
	CameraPose pose;
	pose.position = transform.translation;
	const auto q = XMLoadFloat4(&transform.rotation);
	XMFLOAT3 forward;
	XMStoreFloat3(&forward, XMVector3Rotate(XMVectorSet(0, 0, 1, 0), q));
	XMStoreFloat3(&pose.up, XMVector3Rotate(XMVectorSet(0, 1, 0, 0), q));
	pose.target = {pose.position.x + forward.x, pose.position.y + forward.y,
	               pose.position.z + forward.z};
	return pose;
}

/// <summary>
/// 追従結果を物体のTransformへ反映する
/// </summary>
/// <param name="pose">追従結果の位置・注視点・上方向</param>
/// <param name="transform">位置と回転を更新するTransform。拡大率は保持する</param>
/// <returns>true:成功 false:描画姿勢が無効</returns>
bool SceneCameraUtils::ApplyPose(const CameraPose &pose, Transform &transform) {
	if (!Camera::IsValidPose(pose)) {
		return false;
	}

	using namespace DirectX;
	const auto view =
	    XMMatrixLookAtLH(XMLoadFloat3(&pose.position),
	                     XMLoadFloat3(&pose.target), XMLoadFloat3(&pose.up));
	const auto world = XMMatrixInverse(nullptr, view);
	XMFLOAT4 rotation;
	XMStoreFloat4(&rotation, XMQuaternionRotationMatrix(world));

	if (!TransformUtils::TryNormalizeRotation(rotation, rotation)) {
		return false;
	}

	transform.translation = pose.position;
	transform.rotation = rotation;
	return true;
}

bool SceneCameraUtils::BlendPose(const CameraPose &from, const CameraPose &to,
                                 float fraction, CameraPose &result) {
	Transform source, target;
	if (!ApplyPose(from, source) || !ApplyPose(to, target))
		return false;
	using namespace DirectX;
	XMStoreFloat4(&target.rotation,
	              XMQuaternionSlerp(XMLoadFloat4(&source.rotation),
	                                XMLoadFloat4(&target.rotation), fraction));
	target.translation = {std::lerp(from.position.x, to.position.x, fraction),
	                      std::lerp(from.position.y, to.position.y, fraction),
	                      std::lerp(from.position.z, to.position.z, fraction)};
	const auto pose = FromTransform(target);
	if (!Camera::IsValidPose(pose))
		return false;
	result = pose;
	return true;
}

CameraPose
SceneCameraUtils::FromWorldTransform(const SceneWorldTransform &world) {
	Transform transform;
	transform.translation = world.GetPosition();
	transform.rotation = world.rotation;
	return FromTransform(transform);
}

bool SceneCameraUtils::ApplyWorldPose(Scene &scene, SceneObjectId id,
                                      const CameraPose &pose) {
	Transform transform;
	return ApplyPose(pose, transform) &&
	       SceneHierarchy::SetWorldPose(scene, id, transform.translation,
	                                    transform.rotation);
}

namespace {
/// <summary>
/// 追従元のCameraと設定を検証し、自己参照でない追従先を取得する
/// </summary>
/// <param name="scene">参照するシーン</param>
/// <param name="id">Follow CameraのID</param>
/// <returns>有効な追従先。設定や対象が無効ならnullptr</returns>
const SceneObject *FollowTarget(const Scene &scene, SceneObjectId id) {
	const auto *object = scene.FindObject(id);

	if (!object || !object->followCamera || !object->camera ||
	    object->character || !object->camera->IsValid() ||
	    !TransformUtils::IsValid(object->transform) ||
	    !object->followCamera->IsValid() ||
	    object->followCamera->target == id) {
		return nullptr;
	}

	return scene.FindObject(object->followCamera->target);
}

/// <summary>
/// 指定した依存順で追従姿勢を解決する。衝突判定には作業シーン全体の形状を使う
/// </summary>
/// <param name="working">一時シーン。成功するまで公開シーンには反映しない</param>
/// <param name="order">親と追従先が先に現れる物体ID一覧</param>
/// <param name="error">失敗理由。成功時は変更しない</param>
/// <param name="invalidObject">指定時は失敗した物体のID</param>
/// <returns>true:成功 false:対象・形状・姿勢が無効</returns>
bool ApplyInitialFollows(Scene &working,
                         const std::vector<SceneObjectId> &order,
                         std::string &error, SceneObjectId *invalidObject) {
	SceneCameraUtils::FollowObstacleCache obstacles(working);

	for (const auto id : order) {
		const auto &object = *working.FindObject(id);
		if (!SceneActivity::IsActive(working, id) || !object.followCamera)
			continue;
		DirectX::XMFLOAT3 target;

		if (!SceneHierarchy::GetWorldPosition(
		        working, object.followCamera->target, target)) {
			error = std::format(
			    "Follow Camera target transform is invalid. Object ID: {}.",
			    id);
			if (invalidObject)
				*invalidObject = id;
			return false;
		}

		auto pose = SceneCameraUtils::MakeFollowPose(target, *object.followCamera);
		if (!obstacles.AvoidObstacles(id, pose) ||
		    !SceneCameraUtils::ApplyWorldPose(working, id, pose)) {
			error = std::format("Follow Camera pose is invalid. Object ID: {}.",
			                    id);
			if (invalidObject)
				*invalidObject = id;
			return false;
		}

		obstacles.TransformChanged(id);
	}

	return true;
}
} // namespace

bool SceneCameraUtils::ResolveInitialDependencies(const Scene &scene,
                                                  SceneObjectId id,
                                                  Scene &result,
                                                  SceneWorldTransform &world) {
	if (!scene.Contains(id)) {
		return false;
	}

	// 依存の検証は対象の枝だけに限定し、障害物は元のシーン全体から参照する。
	std::map<SceneObjectId, SceneObject> objects;
	std::vector<SceneObjectId> pending{id};

	while (!pending.empty()) {
		const auto current = pending.back();
		pending.pop_back();

		if (current == 0 || objects.contains(current)) {
			continue;
		}

		const auto *node = scene.FindObject(current);

		if (!node) {
			return false;
		}

		objects.emplace(current, *node);
		pending.push_back(node->GetParentId());

		if (node->followCamera && SceneActivity::IsActive(scene, current)) {
			pending.push_back(node->followCamera->target);
		}
	}

	try {
		Scene dependencies, working;
		dependencies.ReplaceObjects(std::move(objects));
		std::vector<SceneObjectId> order;
		std::string error;

		if (!GetUpdateOrder(dependencies, order, error)) {
			return false;
		}

		working.CopyFrom(scene);

		if (!ApplyInitialFollows(working, order, error, nullptr)) {
			return false;
		}

		if (!SceneHierarchy::GetWorldTransform(working, id, world)) {
			return false;
		}

		result.AdoptValidated(working);
		return true;
	} catch (const std::exception &) {
		return false;
	}
}

bool SceneCameraUtils::GetInitialTransform(const Scene &scene, SceneObjectId id,
                                           Transform &resultTransform) {
	const auto *object = scene.FindObject(id);

	if (!object || !object->camera || !object->camera->IsValid()) {
		return false;
	}

	Scene resolved;
	SceneWorldTransform world;
	Transform transform;
	if (!ResolveInitialDependencies(scene, id, resolved, world) ||
	    !ApplyPose(FromWorldTransform(world), transform)) {
		return false;
	}

	resultTransform = transform;
	return true;
}

bool SceneCameraUtils::GetInitialPose(const Scene &scene, SceneObjectId id,
                                      CameraPose &pose) {
	Transform transform;

	if (!GetInitialTransform(scene, id, transform)) {
		return false;
	}

	pose = FromTransform(transform);
	return true;
}

bool SceneCameraUtils::CanSetFollowTarget(const Scene &scene, SceneObjectId id,
                                          SceneObjectId target) {
	if (!scene.Contains(id)) {
		return false;
	}

	std::vector<SceneObjectId> pending{target};
	std::set<SceneObjectId> visited;

	while (!pending.empty()) {
		const auto current = pending.back();
		pending.pop_back();

		if (current == id) {
			return false;
		}

		if (current == 0 || !visited.insert(current).second) {
			continue;
		}

		const auto *node = scene.FindObject(current);

		if (!node) {
			return false;
		}

		pending.push_back(node->GetParentId());

		if (node->followCamera) {
			pending.push_back(node->followCamera->target);
		}
	}

	// 対象側に既存の循環があっても許可しない。依存先だけの部分グラフを検証する。
	std::map<SceneObjectId, std::set<SceneObjectId>> dependencies;

	for (const auto current : visited) {
		const auto &node = *scene.FindObject(current);
		if (node.GetParentId())
			dependencies[current].insert(node.GetParentId());
		if (node.followCamera && node.followCamera->target)
			dependencies[current].insert(node.followCamera->target);
		dependencies.try_emplace(current);
	}

	while (!dependencies.empty()) {
		auto ready = std::find_if(
		    dependencies.begin(), dependencies.end(),
		    [](const auto &entry) { return entry.second.empty(); });
		if (ready == dependencies.end())
			return false;
		const auto completed = ready->first;
		dependencies.erase(ready);

		for (auto &[key, values] : dependencies) {
			(void)key;
			values.erase(completed);
		}
	}

	return true;
}

namespace {

std::vector<SceneObjectId> SortReadyObjects(
    std::map<SceneObjectId, std::set<SceneObjectId>> &dependencies,
    std::map<SceneObjectId, std::vector<SceneObjectId>> &dependents,
    std::set<SceneObjectId> &ready) {
	std::vector<SceneObjectId> result;
	result.reserve(dependencies.size());

	while (!ready.empty()) {
		const auto id = *ready.begin();
		ready.erase(ready.begin());
		result.push_back(id);

		for (const auto child : dependents[id]) {
			auto &values = dependencies.at(child);
			values.erase(id);
			if (values.empty())
				ready.insert(child);
		}

		dependencies.erase(id);
	}
	return result;
}

SceneObjectId FindCycleMember(
    const std::map<SceneObjectId, std::set<SceneObjectId>> &dependencies) {
	auto current = dependencies.begin()->first;
	std::set<SceneObjectId> visited;
	while (visited.insert(current).second)
		current = *dependencies.at(current).begin();
	return current;
}

} // namespace

bool SceneCameraUtils::GetUpdateOrder(const Scene &scene,
                                      std::vector<SceneObjectId> &order,
                                      std::string &error,
                                      SceneObjectId *invalidObject) {
	if (invalidObject)
		*invalidObject = 0;
	error.clear();
	const auto fail = [&](SceneObjectId id, std::string_view reason) {
		const auto *object = scene.FindObject(id);
		error = std::format(
		    "{} Object: \"{}\" (ID {}).", reason,
		    object && !object->name.empty() ? object->name : "Object", id);
		if (invalidObject)
			*invalidObject = id;
		return false;
	};
	std::map<SceneObjectId, std::set<SceneObjectId>> dependencies;
	std::map<SceneObjectId, std::vector<SceneObjectId>> dependents;
	std::set<SceneObjectId> ready;
	SceneActivity::States active;

	if (!SceneActivity::BuildStates(scene, active)) {
		return fail(0, "The parent hierarchy is invalid.");
	}

	for (const auto &[id, object] : scene.GetObjects()) {
		auto &values = dependencies[id];

		if (object.GetParentId()) {
			if (!scene.Contains(object.GetParentId()))
				return fail(id, "The parent does not exist.");
			values.insert(object.GetParentId());
		}

		if (active.at(id) && object.followCamera) {
			if (!FollowTarget(scene, id))
				return fail(id,
				            "Follow Camera requires a valid Camera, target, "
				            "and no Character Controller on the same object.");
			values.insert(object.followCamera->target);
		}

		if (values.empty())
			ready.insert(id);
		for (auto dependency : values)
			dependents[dependency].push_back(id);
	}

	auto result = SortReadyObjects(dependencies, dependents, ready);

	if (!dependencies.empty()) {
		// 未解決の依存先をたどり、循環そのものに含まれる物体を通知する。
		return fail(FindCycleMember(dependencies),
		            "Parent and Follow Camera dependencies form a cycle.");
	}

	order.swap(result);
	return true;
}

bool SceneCameraUtils::ResolveInitialScene(const Scene &source, Scene &result,
                                           std::string &error,
                                           SceneObjectId *invalidObject) {
	std::vector<SceneObjectId> order;
	if (!GetUpdateOrder(source, order, error, invalidObject))
		return false;
	Scene working;
	working.CopyFrom(source);

	if (!ApplyInitialFollows(working, order, error, invalidObject)) {
		return false;
	}

	SceneHierarchy::WorldTransforms transforms;

	if (!SceneHierarchy::BuildWorldTransforms(working, transforms)) {
		error = "World transforms cannot be represented.";
		return false;
	}

	result.AdoptValidated(working);
	return true;
}

bool SceneCameraUtils::MatchFollowPose(const CameraPose &pose,
                                       const DirectX::XMFLOAT3 &target,
                                       FollowCameraSettings &settings) {
	if (!settings.IsValid() || !MathUtils::IsFinite(target) ||
	    !Camera::IsValidPose(pose)) {
		return false;
	}

	using namespace DirectX;
	XMFLOAT3 direction;
	XMStoreFloat3(&direction, XMVector3Normalize(XMVectorSubtract(
	                              XMLoadFloat3(&pose.target),
	                              XMLoadFloat3(&pose.position))));
	const double horizontal =
	    std::hypot(double(direction.x), double(direction.z));

	if (horizontal == 0) {
		return false;
	}

	auto result = settings;
	result.offset = {pose.position.x - target.x, pose.position.y - target.y,
	                 pose.position.z - target.z};
	double maximumDistance = (std::numeric_limits<double>::max)();
	const float offsets[]{result.offset.x, result.offset.y, result.offset.z};
	const float directions[]{direction.x, direction.y, direction.z};

	// 設定可能なボックスから視線が出るまでの距離を求める。
	for (unsigned int i = 0; i < 3; ++i) {
		if (!std::isfinite(offsets[i]) ||
		    std::abs(offsets[i]) > FollowCameraSettings::kMaximumOffset) {
			return false;
		}

		if (directions[i] != 0) {
			const double boundary = directions[i] > 0
			                            ? FollowCameraSettings::kMaximumOffset
			                            : -FollowCameraSettings::kMaximumOffset;
			maximumDistance =
			    (std::min)(maximumDistance,
			               (boundary - offsets[i]) / directions[i]);
		}
	}

	const double originalDistance =
	    std::hypot(double(settings.lookOffset.x) - settings.offset.x,
	               double(settings.lookOffset.y) - settings.offset.y,
	               double(settings.lookOffset.z) - settings.offset.z);
	// 最小水平距離には余裕を持たせ、設定の境界では収まる距離へ短縮する。
	const double minimumDistance =
	    std::sqrt(FollowCameraSettings::kMinimumHorizontalDistanceSquared) /
	    horizontal;
	const double distance =
	    (std::min)(maximumDistance,
	               (std::max)(originalDistance, minimumDistance * 2));

	if (!std::isfinite(distance) || distance <= 0) {
		return false;
	}

	result.lookOffset = {
	    static_cast<float>(result.offset.x + direction.x * distance),
	    static_cast<float>(result.offset.y + direction.y * distance),
	    static_cast<float>(result.offset.z + direction.z * distance)};

	if (!result.IsValid()) {
		return false;
	}

	settings = result;
	return true;
}
