#include "gameplay/SceneSimulation.h"
#include "gameplay/SceneRunDiagnostics.h"
#include "gameplay/SceneControls.h"
#include "animation/AnimationClipAsset.h"
#include "gameplay/SceneCameraUtils.h"
#include "gameplay/SceneValidation.h"
#include "graphics/camera/Camera.h"
#include "math/TransformUtils.h"
#include "physics/ColliderUtils.h"
#include "scene/SceneActivity.h"
#include "scene/SceneHierarchy.h"
#include "scene/SceneSerializer.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <exception>
#include <format>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <string_view>

namespace {
struct FrameRespawns {
	std::set<SceneObjectId> characters;
	std::vector<SceneObjectId> movedSubtrees;

	bool Teleport(const Scene &scene, SceneObjectId id, CharacterController &controller,
	              const DirectX::XMFLOAT3 &spawn, const CollisionWorld &world) {
		if (!controller.Teleport(spawn, world))
			return false;

		std::vector<SceneObjectId> subtree;
		if (!SceneHierarchy::GetSubtree(scene, id, subtree))
			return false;
		characters.insert(id);
		movedSubtrees.insert(movedSubtrees.end(), subtree.begin(), subtree.end());
		return true;
	}
};

struct FollowTargetPose {
	CameraPose pose;
	bool orbiting = false;
};

FollowTargetPose MakeFollowTargetPose(
    const std::map<SceneObjectId, FollowCameraOrbit> &orbits, SceneObjectId id,
    const DirectX::XMFLOAT3 &target, const FollowCameraSettings &settings) {
	if (const auto orbit = orbits.find(id); orbit != orbits.end())
		return {orbit->second.MakePose(target, settings), true};
	return {SceneCameraUtils::MakeFollowPose(target, settings), false};
}

void BlendFollowPose(CameraPose &pose, const CameraPose &desired,
                     float smoothing, float seconds, bool snap, bool orbiting) {
	const float blend = snap || smoothing == 0
	                        ? 1.0f
	                        : static_cast<float>(-std::expm1(
	                              -double(smoothing) *
	                              std::min(seconds, 0.1f)));
	const auto lerp = [blend](auto &a, const auto &b) {
		a.x += (b.x - a.x) * blend;
		a.y += (b.y - a.y) * blend;
		a.z += (b.z - a.z) * blend;
	};
	lerp(pose.target, desired.target);

	if (orbiting) {
		// 注視点の追従だけを補間し、旋回中に半径が縮んで対象を横切ることを避ける。
		pose.position = {
		    pose.target.x + desired.position.x - desired.target.x,
		    pose.target.y + desired.position.y - desired.target.y,
		    pose.target.z + desired.position.z - desired.target.z};
	} else {
		lerp(pose.position, desired.position);
	}
}

void ResolveFollowObstacles(SceneCameraUtils::FollowObstacleCache &obstacles,
                            SceneObjectId id, const CameraPose &previous,
                            CameraPose &pose) {
	if (obstacles.AvoidObstacles(id, pose))
		return;
	pose.position = previous.position;
	if (!Camera::IsValidPose(pose))
		pose = previous;
}

bool UpdateFollowCamera(
    Scene &scene, SceneObjectId id, const SceneObject &object, float seconds,
    const std::set<SceneObjectId> &respawned,
    const std::map<SceneObjectId, FollowCameraOrbit> &orbits,
    std::map<SceneObjectId, CameraPose> &follows,
    SceneCameraUtils::FollowObstacleCache &cameraObstacles) {
	const auto &settings = *object.followCamera;
	const auto found = follows.find(id);
	DirectX::XMFLOAT3 target;
	if (!object.camera || found == follows.end() ||
	    !SceneHierarchy::GetWorldPosition(scene, settings.target, target))
		return false;
	const auto desired = MakeFollowTargetPose(orbits, id, target, settings);
	auto &pose = found->second;
	const auto previous = pose;
	BlendFollowPose(pose, desired.pose, settings.smoothing, seconds,
	                respawned.contains(settings.target), desired.orbiting);

	ResolveFollowObstacles(cameraObstacles, id, previous, pose);

	if (!SceneCameraUtils::ApplyWorldPose(scene, id, pose))
		return false;
	cameraObstacles.TransformChanged(id);
	return true;
}

void AppendFinalContactEvents(std::vector<TriggerEvent> &events,
                              const TriggerWorld &triggers) {
	for (const auto &event : triggers.GetEvents()) {
		// 移動中に通知済みの接触には、フレーム終端の継続通知を重ねない。
		if (event.type == TriggerEvent::Type::STAY &&
		    std::ranges::find(events, event.contact, &TriggerEvent::contact) != events.end())
			continue;
		events.push_back(event);
	}
}

bool SynchronizeCharacterCollision(const Scene &scene, SceneObjectId id,
                                    CharacterController &controller,
                                    CollisionWorld &world,
                                    const RigidBodyWorld *physics) {
	SceneWorldTransform transform;
	return world.RebuildExcludingSubtree(scene, id, nullptr, physics) &&
	       SceneHierarchy::GetWorldTransform(scene, id, transform) &&
	       controller.SynchronizeWorldMatrix(transform.matrix, world);
}

bool SynchronizeCharacterCollisions(
    const Scene &scene, std::map<SceneObjectId, CharacterController> &controllers,
    const RigidBodyWorld *physics, SceneObjectId inputCharacter,
    CollisionWorld &scratchWorld, CollisionWorld &inputWorld) {
	for (auto &[id, controller] : controllers) {
		if (!SynchronizeCharacterCollision(scene, id, controller, scratchWorld, physics)) {
			return false;
		}
		if (id == inputCharacter) {
			// 操作対象自身を除いた衝突ワールドを、次の処理でも使う。
			inputWorld = std::move(scratchWorld);
		}
	}
	if (inputCharacter != 0) {
		return true;
	}
	return inputWorld.Rebuild(scene, {}, nullptr, physics);
}

void ClearPrefabLinks(Scene &scene) {
	for (const auto &entry : scene.GetObjects())
		scene.FindObject(entry.first)->prefabLink.reset();
}

SceneObjectId SelectInputCharacter(const Scene &scene, SceneObjectId previous = 0) {
	// 明示指定を最優先し、同じ優先度ではID順の先頭を選ぶ。
	enum class Priority { NONE, ACTIVE, INPUT_ENABLED, PREVIOUS };
	Priority best = Priority::NONE;
	SceneObjectId selected = 0;
	for (const auto &[id, object] : scene.GetObjects()) {
		if (!object.character || !SceneActivity::IsActive(scene, id))
			continue;

		if (object.character->preferredInputTarget)
			return id;

		const auto priority = id == previous ? Priority::PREVIOUS
		                      : object.character->inputEnabled ? Priority::INPUT_ENABLED
		                                                       : Priority::ACTIVE;
		if (priority > best) {
			selected = id;
			best = priority;
		}
	}
	return selected;
}

/// <summary>
/// 遷移先の候補シーンで、操作対象のキャラクターをタグ付き物体の位置へ移す
/// </summary>
/// <param name="scene">読み込んだ直後の遷移先</param>
/// <param name="tag">到着地点のタグ。空は元の配置を使う</param>
/// <param name="error">失敗理由</param>
/// <param name="invalidObject">特定できる場合は遷移先の問題物体を返す</param>
/// <returns>true:準備成功 false:到着地点か操作対象を解決できない、または位置が無効</returns>
bool PlaceSceneArrival(Scene &scene, std::string_view tag, std::string &error,
                       SceneObjectId &invalidObject) {
	invalidObject = 0;
	if (tag.empty())
		return true;

	const auto fail = [&](std::string reason, SceneObjectId object = 0) {
		error = std::move(reason);
		invalidObject = object;
		return false;
	};
	SceneObjectId arrival = 0;
	for (const auto &[id, object] : scene.GetObjects()) {
		if (object.tag != tag || !SceneActivity::IsActive(scene, id))
			continue;
		if (arrival)
			return fail(std::format("Arrival Tag '{}' matches multiple active objects.", tag), id);
		arrival = id;
	}

	if (!arrival)
		return fail(std::format(
		    "Arrival Tag '{}' has no active object in the destination scene.", tag));

	const auto character = SelectInputCharacter(scene);
	if (!character)
		return fail("A tagged arrival requires an active Character Controller.");

	DirectX::XMFLOAT3 position;
	if (!SceneHierarchy::GetWorldPosition(scene, arrival, position))
		return fail("Could not resolve the world position of the Arrival Tag.", arrival);
	if (!SceneHierarchy::SetWorldPosition(scene, character, position))
		return fail("The destination Character Controller cannot be placed at the Arrival Tag.",
		            character);

	return true;
}
} // namespace

bool SceneSimulation::Start(const Scene &source, std::string &error,
                            const CameraPose &fallbackPose,
                            SceneObjectId *invalidObject,
                            std::string_view initialScriptData) {
	// 呼び出し元が用意したシーンで開始する。遷移先としての読込元パスは持たない。
	return StartScene(source, error, fallbackPose, invalidObject, initialScriptData,
	                  /*loadedScenePath=*/{});
}

bool SceneSimulation::Validate(const Scene &source, std::string &error,
                               const CameraPose &fallbackPose,
                               SceneObjectId &invalidObject) {
	invalidObject = 0;
	try {
		Scene runtime;
		runtime.CopyFrom(source);
		return ValidateArrival(std::move(runtime), {}, error, fallbackPose, invalidObject);
	} catch (const std::exception &exception) {
		error = exception.what();
		return false;
	}
}

bool SceneSimulation::ValidateArrival(Scene &&runtime, std::string_view tag,
                                      std::string &error,
                                      const CameraPose &fallbackPose,
                                      SceneObjectId &invalidObject) {
	invalidObject = 0;
	try {
		if (!PlaceSceneArrival(runtime, tag, error, invalidObject))
			return false;

		ClearPrefabLinks(runtime);

		SceneSimulation check;
		return check.Configure(runtime, error, fallbackPose, &invalidObject,
		                       ConfigureMode::FRESH_STATE);
	} catch (const std::exception &exception) {
		error = exception.what();
		return false;
	}
}

bool SceneSimulation::StartScene(
    const Scene &source, std::string &error, const CameraPose &fallbackPose,
    SceneObjectId *invalidObject, std::string_view initialScriptData,
    std::shared_ptr<const std::filesystem::path> loadedScenePath) {
	if (invalidObject)
		*invalidObject = 0;
	try {
		if (sceneRevision_ == (std::numeric_limits<std::uint64_t>::max)()) {
			error = "The scene revision limit was reached.";
			return false;
		}

		if (audioRevision_ == (std::numeric_limits<std::uint64_t>::max)()) {
			error = "The simulation audio revision limit was reached.";
			return false;
		}

		// 開始時のシーンを再利用できるのは、そのシーン自身から再開する場合。
		std::shared_ptr<const Scene> startSnapshot;
		if (&source == origin_.snapshot.get()) {
			startSnapshot = origin_.snapshot;
		} else {
			auto snapshot = std::make_shared<Scene>();
			snapshot->CopyFrom(source);
			ClearPrefabLinks(*snapshot);
			startSnapshot = std::move(snapshot);
		}

		SceneSimulation working;
		working.origin_ = {std::move(startSnapshot), std::move(loadedScenePath)};
		working.resourceLoaders_ = resourceLoaders_;
		working.rigidBodyGravity_ = rigidBodyGravity_;
		working.sharedScriptData_ = initialScriptData;
		Scene candidate;
		candidate.CopyFrom(*working.origin_.snapshot);
		if (!working.Configure(candidate, error, fallbackPose,
		                       invalidObject, ConfigureMode::FRESH_STATE)) {
			return false;
		}

		if (!working.RunStartup(error, invalidObject))
			return false;

		working.sceneRevision_ = sceneRevision_ + 1;
		CommitSceneUpdate(working);
		return true;
	} catch (const std::exception &exception) {
		error = exception.what();
		return false;
	}
}

bool SceneSimulation::PlayStartupClips(std::string &error, SceneObjectId *invalidObject) {
	// クリップ開始時にシーンを置き換える場合があるため、先に対象IDを集める。
	std::vector<SceneObjectId> autoplay;
	for (const auto &[id, object] : scene_.GetObjects()) {
		if (object.animationClip && object.animationClip->playOnStart &&
		    SceneActivity::IsActive(scene_, id))
			autoplay.push_back(id);
	}

	const auto failed = std::ranges::find_if(autoplay, [&](SceneObjectId id) {
		return !PlayAnimationClip(id, error);
	});
	if (failed != autoplay.end()) {
		if (invalidObject)
			*invalidObject = *failed;
		return false;
	}

	return true;
}

bool SceneSimulation::RunStartup(std::string &error, SceneObjectId *invalidObject) {
	if (!PlayStartupClips(error, invalidObject))
		return false;

	if (!ApplyScripts(0, {}, ScriptPhase::START, error, invalidObject))
		return false;

	if (!triggers_.Reset(scene_)) {
		error = "Initial Script trigger shapes are invalid.";
		return false;
	}

	const auto events = triggers_.GetEvents();
	frameEvents_.assign(events.begin(), events.end());

	if (!ApplyTriggerActions(error, invalidObject, {})) {
		return false;
	}

	scripts_.QueueTriggers(frameEvents_);
	return true;
}

bool SceneSimulation::SetActive(SceneObjectId id, bool active,
                                std::string &error,
                                SceneObjectId *invalidObject) {
	const SceneActiveChange change{id, active};
	return SetActive(std::span<const SceneActiveChange>{&change, 1}, error,
	                 invalidObject);
}

bool SceneSimulation::SetActive(std::span<const SceneActiveChange> changes,
                                std::string &error,
                                SceneObjectId *invalidObject) {
	error.clear();

	if (invalidObject) {
		*invalidObject = 0;
	}

	if (!playing_ || changes.empty()) {
		error =
		    "Start Play and specify existing objects before changing activity.";
		return false;
	}

	try {
		std::set<SceneObjectId> seen;
		bool changed = false;

		for (const auto &change : changes) {
			const auto *object = scene_.FindObject(change.objectId);

			if (!object || !seen.insert(change.objectId).second) {
				error = "Activity changes require unique, existing object IDs.";

				if (invalidObject) {
					*invalidObject = change.objectId;
				}

				return false;
			}

			changed |= object->active != change.active;
		}

		if (!changed) {
			return true;
		}

		Scene working;
		working.CopyFrom(scene_);
		for (const auto &change : changes)
			working.FindObject(change.objectId)->active = change.active;

		SceneSimulation next;
		next.CopyFrom(*this);

		if (!next.Configure(working, error, next.fallbackPose_, invalidObject,
		                    ConfigureMode::KEEP_STATE)) {
			return false;
		}

		const auto events = next.triggers_.GetEvents();
		next.frameEvents_.assign(events.begin(), events.end());
		next.QueueActionSignals(events, next.pendingActionSignals_);
		AdoptCandidate(next);
		return true;
	} catch (const std::exception &exception) {
		error = exception.what();
		return false;
	}
}

struct SceneSimulation::ConfiguredScene {
	SceneAnimations animations;
	std::vector<SceneObjectId> order;
	std::map<SceneObjectId, FollowCameraOrbit> orbits;
	SceneObjectId character{};
	SceneObjectId camera{};
	ScenePhysics physics;
	CollisionWorld world;
	std::map<SceneObjectId, CharacterController> controllers;
	std::map<SceneObjectId, DirectX::XMFLOAT3> spawns;
	std::map<SceneObjectId, CameraPose> follows;
	CameraPose pose{};
	CameraSettings lens{};
	std::optional<TriggerWorld> triggers;
	SceneParticles particles;
	SceneMotion motion;
	SceneScripts scripts;
	SceneUI ui;
	SceneAnimators animators;
};

namespace {
bool ReportConfigureFailure(const Scene &working, SceneObjectId id, std::string_view reason,
                            std::string &error, SceneObjectId *invalidObject) {
	const auto *object = working.FindObject(id);
	error = std::format(
	    "{} Object: \"{}\" (ID {}).", reason,
	    object && !object->name.empty() ? object->name : "Object", id);
	if (invalidObject) {
		*invalidObject = id;
	}

	return false;
}
} // namespace

bool SceneSimulation::PrepareConfigureOrbits(Scene &working, ConfiguredScene &state, bool preserve, std::string &error, SceneObjectId *invalidObject) {
	const auto report = [&](SceneObjectId id, std::string_view reason) {
		return ReportConfigureFailure(working, id, reason, error, invalidObject);
	};

	if (!SceneCameraUtils::GetUpdateOrder(working, state.order, error,
	                                      invalidObject)) {
		return false;
	}


	for (const auto id : state.order) {
		const auto &object = *working.FindObject(id);

		if (!object.followCamera || !object.followCamera->orbit.enabled) {
			continue;
		}

		const auto found = orbitStates_.find(id);

		if (preserve && found != orbitStates_.end()) {
			state.orbits.emplace(id, found->second);
		} else if (SceneActivity::IsActive(working, id) &&
		           !state.orbits[id].Initialize(*object.followCamera)) {
			return report(id, "Orbit Camera settings are invalid.");
		}
	}
	return true;
}

bool SceneSimulation::PrepareConfigureFollowPoses(Scene &working, ConfiguredScene &state, bool preserve, std::string &error, SceneObjectId *invalidObject) {
	const auto report = [&](SceneObjectId id, std::string_view reason) {
		return ReportConfigureFailure(working, id, reason, error, invalidObject);
	};
	if (!preserve) {
		Scene resolved;
		if (!SceneCameraUtils::ResolveInitialScene(working, resolved, error,
		                                           invalidObject)) {
			return false;
		}
		working.AdoptValidated(resolved);
	} else {
		// 継続する追従は現在姿勢を保ち、新しく有効になった枝だけを依存順で初期化する。
		SceneCameraUtils::FollowObstacleCache obstacles(working);
		for (const auto id : state.order) {
			const auto &object = *working.FindObject(id);

			if (!SceneActivity::IsActive(working, id) ||
			    !object.followCamera || followPoses_.contains(id)) {
				continue;
			}

			DirectX::XMFLOAT3 target;

			if (!SceneHierarchy::GetWorldPosition(
			        working, object.followCamera->target, target)) {
				return report(id,
				            "Follow Camera target transform is invalid.");
			}

			auto state.pose = MakeFollowTargetPose(state.orbits, id, target, *object.followCamera).pose;
			if (!obstacles.AvoidObstacles(id, state.pose) ||
			    !SceneCameraUtils::ApplyWorldPose(working, id, state.pose)) {
				return report(
				    id, "The newly active Follow Camera pose is invalid.");
			}
			obstacles.TransformChanged(id);
		}
	}
	return true;
}

bool SceneSimulation::ValidateConfigureScene(Scene &working, bool preserve, const CameraPose &fallbackPose, std::string &error, SceneObjectId *invalidObject) {
	const auto report = [&](SceneObjectId id, std::string_view reason) {
		return ReportConfigureFailure(working, id, reason, error, invalidObject);
	};
	for (const auto &[id, object] : working.GetObjects()) {
		if (object.animationClip && object.animationClip->usesAsset) {
			AnimationClipComponent resolved;
			std::string issue;
			if (!AnimationClipAsset::Resolve(*object.animationClip, resolved, issue))
				return report(id, issue);
			working.FindObject(id)->animationClip = std::move(resolved);
		}
	}

	// 現在の姿勢を検証し、既存の追従や移動を開始時へ巻き戻さない。
	const auto issues =
	    SceneValidation::Inspect(working, fallbackPose, false,
	                             preserve ? &world_ : nullptr);
	if (!issues.empty()) {
		error = issues.front().message;

		if (invalidObject) {
			*invalidObject = issues.front().objectId;
		}

		return false;
	}
	return true;
}

namespace {
bool ValidateConfigureSpawn(const SceneObject &object, const CharacterController &controller,
                            const SceneWorldTransform &transform, const CollisionWorld &characterWorld,
                            bool continuing, DirectX::XMFLOAT3 &spawn) {
	if (object.respawn) {
		const auto &settings = *object.respawn;
		if (!settings.useStartPosition)
			spawn = settings.position;
		auto placement = controller;
		if (!settings.IsSafe(spawn) ||
		    (!continuing && !settings.IsSafe(transform.GetPosition())) ||
		    !placement.Teleport(spawn, characterWorld))
			return false;
	}
	return true;
}
} // namespace

bool SceneSimulation::PrepareConfigureCharacter(
    const Scene &working, ConfiguredScene &state, SceneObjectId id, const SceneObject &object,
    bool preserve, std::string &error, SceneObjectId *invalidObject) {
	const auto report = [&](SceneObjectId target, std::string_view reason) {
		return ReportConfigureFailure(working, target, reason, error, invalidObject);
	};
	SceneObjectId invalidCollider = 0;
	auto characterWorld = state.world;
	if (!characterWorld.RebuildExcludingSubtree(working, id, &invalidCollider, state.physics.GetWorld()))
		return report(invalidCollider ? invalidCollider : id, "Character collision world is invalid.");

	auto &controller = state.controllers[id];
	const auto existing = controllers_.find(id);
	const bool continuing = preserve && existing != controllers_.end();
	if (continuing)
		controller = existing->second;
	SceneWorldTransform transform;
	if (!SceneHierarchy::GetWorldTransform(working, id, transform) ||
	    (continuing ? (!controller.SetSettings(*object.character) ||
	                   !controller.SynchronizeWorldMatrix(transform.matrix, characterWorld) ||
	                   !controller.RefreshContacts(characterWorld))
	                : !controller.Initialize(transform.matrix, *object.collider,
	                                         *object.character, characterWorld)))
		return report(id, "The character overlaps a collider or has an invalid world transform.");

	auto &spawn = state.spawns[id];
	spawn = continuing ? spawns_.at(id) : transform.GetPosition();
	if (!ValidateConfigureSpawn(object, controller, transform, characterWorld, continuing, spawn))
		return report(id, "The character and its respawn point must be on the safe side of "
		                  "the respawn boundary and outside solid colliders.");

	if (id == state.character)
		state.world = std::move(characterWorld);
	return true;
}

bool SceneSimulation::PrepareConfigureCharacters(const Scene &working, ConfiguredScene &state, bool preserve, std::string &error, SceneObjectId *invalidObject) {
	const auto report = [&](SceneObjectId id, std::string_view reason) {
		return ReportConfigureFailure(working, id, reason, error, invalidObject);
	};
	const auto *previousInput = preserve ? scene_.FindObject(character_) : nullptr;
	const auto previous = previousInput && previousInput->character &&
	                      !previousInput->character->preferredInputTarget ? character_ : 0;
	state.character = SelectInputCharacter(working, previous);
	state.camera = SceneCameraUtils::FindPrimary(working);

	state.physics = preserve ? physics_ : ScenePhysics{rigidBodyGravity_};
	if (!state.physics.Configure(working, preserve, error, invalidObject))
		return false;
	state.world = preserve ? world_ : CollisionWorld{};
	for (const auto &[id, object] : working.GetObjects()) {
		if (!object.character || !SceneActivity::IsActive(working, id))
			continue;
		if (!PrepareConfigureCharacter(working, state, id, object, preserve, error, invalidObject))
			return false;
	}
	if (!state.character && !state.world.Rebuild(working, {}, nullptr, state.physics.GetWorld()))
		return report(0, "Collider cannot be represented at its world transform.");
	return true;
}

bool SceneSimulation::PrepareConfigureCameras(Scene &working, ConfiguredScene &state, bool preserve, const CameraPose &fallbackPose, std::string &error, SceneObjectId *invalidObject) {
	const auto report = [&](SceneObjectId id, std::string_view reason) {
		return ReportConfigureFailure(working, id, reason, error, invalidObject);
	};
	SceneCameraUtils::FollowObstacleCache initialObstacles(working);

	for (const auto id : state.order) {
		const auto &object = *working.FindObject(id);

		if (!SceneActivity::IsActive(working, id) || !object.followCamera) {
			continue;
		}

		if (preserve) {
			const auto found = followPoses_.find(id);

			if (found != followPoses_.end()) {
				state.follows.emplace(id, found->second);
				continue;
			}
		}

		DirectX::XMFLOAT3 target;
		if (!SceneHierarchy::GetWorldPosition(
		        working, object.followCamera->target, target)) {
			return report(id, "Follow Camera target transform is invalid.");
		}

		auto state.pose = MakeFollowTargetPose(state.orbits, id, target, *object.followCamera).pose;
		if (!initialObstacles.AvoidObstacles(id, state.pose)) {
			return report(id, "Follow Camera pose is invalid.");
		}

		state.follows.emplace(id, state.pose);
	}

	state.pose = fallbackPose;

	if (state.camera) {
		if (!SceneCameraUtils::GetWorldPose(working, state.camera, state.pose)) {
			return report(state.camera, "Camera world transform is invalid.");
		}

	}

	state.lens = state.camera ? working.FindObject(state.camera)->camera->settings
	                         : CameraSettings{};
	if (!Camera::IsValidPose(state.pose) || !state.lens.IsValid()) {
		return report(state.camera, "Camera pose or projection is invalid.");
	}
	return true;
}

bool SceneSimulation::PrepareConfigureSystems(Scene &working, ConfiguredScene &state, bool preserve, bool deferTriggerUpdate, std::string &error, SceneObjectId *invalidObject) {
	const auto report = [&](SceneObjectId id, std::string_view reason) {
		return ReportConfigureFailure(working, id, reason, error, invalidObject);
	};
	if (!deferTriggerUpdate) {
		if (preserve)
			state.triggers.emplace(triggers_);
		else
			state.triggers.emplace();
		if (preserve ? !state.triggers->Update(working) : !state.triggers->Reset(working))
			return report(0, "Trigger world shapes or hierarchy are invalid.");
	}

	state.particles = particles_;
	if (!state.particles.Configure(working, preserve, error, invalidObject))
		return false;
	state.motion = motion_;
	if (!state.motion.Configure(working, preserve))
		return report(0, "Motion Path settings are invalid.");
	state.scripts = scripts_;
	if (!state.scripts.Configure(working, preserve, error, invalidObject))
		return false;
	state.ui = preserve ? ui_ : SceneUI{};
	if (!state.ui.Refresh(working, error))
		return false;
	if (resourceLoaders_.preparePrefabs &&
	    !resourceLoaders_.preparePrefabs(state.scripts.GetPrefabScenes(), error))
		return false;
	state.animators = animators_;
	if (!state.animators.Configure(working, preserve, error, invalidObject,
	                         resourceLoaders_.loadAnimatorModel, state.scripts.GetPrefabScenes()))
		return false;
	return true;
}

void SceneSimulation::CommitConfiguration(Scene &working, ConfiguredScene &state, bool preserve, const CameraPose &fallbackPose) {
	// 全候補が有効な場合だけ確定し、失敗時は再生シーンと実行状態をすべて保持する。
	scene_.AdoptValidated(working);
	world_ = std::move(state.world);
	if (state.triggers)
		triggers_ = std::move(*state.triggers);
	controllers_.swap(state.controllers);
	motion_ = std::move(state.motion);
	animations_ = std::move(state.animations);
	particles_ = std::move(state.particles);
	animators_ = std::move(state.animators);
	physics_ = std::move(state.physics);
	scripts_ = std::move(state.scripts);
	ui_ = std::move(state.ui);
	const bool sameInputTarget = preserve && state.character && state.character == character_;
	character_ = state.character;
	if (!preserve || state.camera != camera_)
		cameraTransition_.reset();
	camera_ = state.camera;
	updateOrder_ = std::move(state.order);
	followPoses_ = std::move(state.follows);
	orbitStates_ = std::move(state.orbits);
	cameraSettings_ = state.lens;
	spawns_.swap(state.spawns);

	if (!sameInputTarget) {
		respawnCount_ = 0;
	}

	if (!cameraTransition_)
		pose_ = state.pose;
	fallbackPose_ = fallbackPose;
	playing_ = true;
}

bool SceneSimulation::Configure(Scene &working, std::string &error,
                                const CameraPose &fallbackPose,
                                SceneObjectId *invalidObject, ConfigureMode mode) {
	const bool preserve = mode != ConfigureMode::FRESH_STATE;
	const bool deferTriggerUpdate = mode == ConfigureMode::KEEP_STATE_DEFER_TRIGGERS;
	if (invalidObject) {
		*invalidObject = 0;
	}

	try {
		error.clear();
		ConfiguredScene state;
		state.animations = animations_;
		if (!state.animations.Configure(working, preserve, error, invalidObject))
			return false;
		if (!PrepareConfigureOrbits(working, state, preserve, error, invalidObject))
			return false;
		if (!PrepareConfigureFollowPoses(working, state, preserve, error, invalidObject))
			return false;
		if (!ValidateConfigureScene(working, preserve, fallbackPose, error, invalidObject))
			return false;
		if (!PrepareConfigureCharacters(working, state, preserve, error, invalidObject))
			return false;
		if (!PrepareConfigureCameras(working, state, preserve, fallbackPose, error, invalidObject))
			return false;
		if (!PrepareConfigureSystems(working, state, preserve, deferTriggerUpdate, error, invalidObject))
			return false;
		CommitConfiguration(working, state, preserve, fallbackPose);
		return true;
	} catch (const std::exception &exception) {
		error = exception.what();
		return false;
	}
}

void SceneSimulation::Stop() {
	sharedScriptData_ = "{}";
	playing_ = false;
	pendingScene_.reset();
	failedDestination_.reset();
	origin_ = {};
	quitRequested_ = false;
	gamePaused_ = false;
	cameraTransition_.reset();
	motion_ = SceneMotion{};
	animations_ = SceneAnimations{};
	animationClips_.clear();
	particles_ = SceneParticles{};
	animators_ = SceneAnimators{};
	physics_ = ScenePhysics{};
	scripts_ = SceneScripts{};
	ui_ = SceneUI{};
	frameEvents_.clear();
	audioActions_.clear();
	pendingActionSignals_.clear();
	delayedActions_.clear();
	firedActions_.clear();
	occupiedActions_.clear();
	lastUpdateError_.clear();
	triggers_.Clear();
	collisions_ = CollisionEvents{};
	scene_.Clear();
	character_ = camera_ = 0;
	controllers_.clear();
	spawns_.clear();
	updateOrder_.clear();
	followPoses_.clear();
	orbitStates_.clear();
	respawnCount_ = 0;
}

bool SceneSimulation::Update(float seconds, const CharacterInput &input,
                             const OrbitCameraInput &cameraInput,
                             const UIInput &uiInput,
                             std::span<const GameActionState> actions,
                             SceneObjectId *invalidObject,
                             std::span<const GameActionBinding> destinationBindings,
                             float frameTimeLimit) {
	return UpdateWithControls(seconds, {input, cameraInput}, uiInput, actions,
	                          invalidObject, destinationBindings, frameTimeLimit);
}

bool SceneSimulation::UpdateWithControls(
    float seconds, const SceneControls &controls, const UIInput &uiInput,
    std::span<const GameActionState> actions, SceneObjectId *invalidObject,
    std::span<const GameActionBinding> destinationBindings, float frameTimeLimit) {
	failedDestination_.reset();
	if (invalidObject) {
		*invalidObject = 0;
	}

	if (!playing_) {
		lastUpdateError_ = "Start Play before updating the simulation.";
		return false;
	}
	if (!std::isfinite(seconds) || seconds < 0) {
		lastUpdateError_ = "Simulation time must be finite and non-negative.";
		return false;
	}
	if (!controls.orbit.IsValid() || !uiInput.IsValid() ||
	    !GameActionState::IsValid(actions)) {
		lastUpdateError_ = "Camera, UI, or named action input is invalid.";
		return false;
	}
	const float frameSeconds =
	    frameTimeLimit > 0.0f ? (std::min)(seconds, frameTimeLimit) : seconds;
	try {
		if (quitRequested_)
			return true;
		if (frameSeconds == 0) {
			return RefreshWithoutAdvancingTime(controls, invalidObject);
		}

		if (pendingScene_) {
			if (std::holds_alternative<SceneRestartRequest>(*pendingScene_))
				return RestartCurrentScene(invalidObject);
			return LoadSceneDestination(std::get<SceneLoadRequest>(*pendingScene_),
			                            destinationBindings);
		}
		return RunFrameTransaction(frameSeconds, controls, uiInput, actions, invalidObject);
	} catch (const std::exception &exception) {
		lastUpdateError_ = exception.what();
		return false;
	}
}

bool SceneSimulation::RefreshWithoutAdvancingTime(const SceneControls &controls,
                                                  SceneObjectId *invalidObject) {
	if (!gamePaused_ && !Advance(0.f, controls, invalidObject)) {
		if (lastUpdateError_.empty()) {
			lastUpdateError_ = "The zero-time simulation update failed.";
		}
		return false;
	}

	ui_.Cancel();
	lastUpdateError_.clear();
	return true;
}

bool SceneSimulation::RunFrameTransaction(
    float seconds, const SceneControls &controls,
    const UIInput &uiInput, std::span<const GameActionState> actions,
    SceneObjectId *invalidObject) {
	if (audioRevision_ == (std::numeric_limits<std::uint64_t>::max)()) {
		lastUpdateError_ = "The simulation audio revision limit was reached.";
		return false;
	}

	SceneSimulation working;
	working.CopyFrom(*this);
	working.audioActions_.clear();
	if (!working.RunFrameInPlace(seconds, controls, uiInput, actions, invalidObject)) {
		lastUpdateError_ = std::move(working.lastUpdateError_);
		return false;
	}

	working.lastUpdateError_.clear();
	CommitSceneUpdate(working);
	return true;
}

void SceneSimulation::CommitSceneUpdate(SceneSimulation &candidate) {
	candidate.audioRevision_ = audioRevision_ + 1;
	AdoptCandidate(candidate);
	// 開始処理またはフレーム全体が成功してから、候補のLuaログを出力する。
	scripts_.FlushLogs();
}

namespace {
SceneControls FilterGameplayControls(const SceneControls &controls, bool paused,
                                     bool navigationCaptured, bool pointerCaptured) {
	return {
	    .character = paused || navigationCaptured ? CharacterInput{} : controls.character,
	    .orbit = navigationCaptured || pointerCaptured ? OrbitCameraInput{} : controls.orbit,
	};
}
} // namespace

bool SceneSimulation::RunFrameInPlace(
    float seconds, const SceneControls &frameControls,
    const UIInput &uiInput, std::span<const GameActionState> rawActions,
    SceneObjectId *invalidObject) {
	std::string error;
	const auto fail = [&](SceneObjectId object = 0) {
		if (invalidObject)
			*invalidObject = object;
		lastUpdateError_ = std::move(error);
		return false;
	};
	if (!ui_.Update(scene_, uiInput, error))
		return fail();

	const bool pausedAtFrameStart = gamePaused_;
	const bool navigationCaptured = uiInput.capturesGameplay && ui_.ConsumesNavigation();
	const bool pointerCaptured = uiInput.capturesGameplay && ui_.ConsumesPointer();
	const bool uiCapturedGameplay = navigationCaptured || pointerCaptured;
	const auto gameplayControls = FilterGameplayControls(
	    frameControls, pausedAtFrameStart, navigationCaptured, pointerCaptured);
	if (pausedAtFrameStart) {
		frameEvents_.clear();
		collisions_.ClearEvents();
	} else if (!AdvanceAndCollectCollisions(seconds, gameplayControls, invalidObject)) {
		return false;
	}

	// 一時停止中も再開操作を処理する。UIが入力を使用してもグローバルな INPUT_PRESSED には元の入力を渡す。
	SceneObjectId triggerObject = 0;
	if (!ApplyTriggerActions(error, &triggerObject,
	                         {.seconds = seconds,
	                          .interactPressed = gameplayControls.character.interactPressed,
	                          .namedActions = rawActions,
	                          .blockNamedInteraction = uiCapturedGameplay}))
		return fail(triggerObject);

	auto scriptActions = rawActions;
	std::vector<GameActionState> maskedActions;
	if (uiCapturedGameplay) {
		// Lua には操作名を残し、押下・解放・入力値だけを無効にする。
		maskedActions.reserve(rawActions.size());
		std::ranges::transform(rawActions, std::back_inserter(maskedActions),
		                       [](const GameActionState &action) {
		                       return GameActionState{.name = action.name};
		                       });
		scriptActions = maskedActions;
	}

	auto scriptUIInput = uiInput;
	// UIがポインターを使用した更新では、同じクリックを3D操作へ渡さない。
	scriptUIInput.pointerValid &= !pointerCaptured;
	const float scriptSeconds = pausedAtFrameStart ? 0.f : seconds;
	SceneObjectId scriptObject = 0;
	if (!ApplyScripts(scriptSeconds, gameplayControls.character, ScriptPhase::FRAME,
	                          error, &scriptObject, scriptActions,
	                          &scriptUIInput))
		return fail(scriptObject);
	if (!ui_.Refresh(scene_, error))
		return fail();
	return true;
}

bool SceneSimulation::RestartCurrentScene(SceneObjectId *invalidObject) {
	// 現在のシーンを開始時の状態に戻し、共有スクリプトデータは引き継ぐ。
	std::string error;
	if (StartScene(*origin_.snapshot, error, fallbackPose_, invalidObject,
	               sharedScriptData_, origin_.path))
		return true;
	lastUpdateError_ = std::move(error);
	return false;
}

bool SceneSimulation::LoadSceneDestination(
    const SceneLoadRequest &request,
    std::span<const GameActionBinding> destinationBindings) {
	std::string error;
	const auto &path = request.path;
	const auto fail = [&](std::string message, SceneObjectId objectId = 0,
	                      std::filesystem::path scriptPath = {}) {
		failedDestination_.emplace(FailedSceneDestination{
		    path, objectId, std::move(scriptPath)});
		lastUpdateError_ = std::move(message);
		return false;
	};
	const auto failToPrepare = [&](SceneObjectId objectId,
	                               std::filesystem::path scriptPath = {}) {
		return fail(std::format("{}\n{}{}", error, SceneRunDiagnostics::Destination,
		                        PathUtils::ToUtf8(path)),
		            objectId, std::move(scriptPath));
	};
	Scene destination;
	if (!SceneSerializer::Load(destination, path, &error)) {
		return fail(SceneRunDiagnostics::DestinationLoad +
		            PathUtils::ToUtf8(path) + "\n" + error);
	}

	SceneObjectId invalidObject = 0;
	if (!SceneValidation::ValidateInputs(destination, destinationBindings, error, &invalidObject) ||
	    !PlaceSceneArrival(destination, request.arrivalTag, error, invalidObject)) {
		return failToPrepare(invalidObject);
	}

	// 成功時は保留中の要求が置き換わるため、読込元のパスを先に保持する。
	auto loadedPath = std::make_shared<const std::filesystem::path>(path);
	if (StartScene(destination, error, fallbackPose_, &invalidObject,
	               sharedScriptData_, std::move(loadedPath))) {
		return true;
	}

	if (destination.Contains(invalidObject)) {
		return failToPrepare(
		    invalidObject, SceneScripts::FindFailedScript(destination, invalidObject, error));
	}
	return failToPrepare(0);
}

bool SceneSimulation::AdvanceAndCollectCollisions(
    float seconds, const SceneControls &controls, SceneObjectId *invalidObject) {
	if (!Advance(seconds, controls, invalidObject)) {
		if (lastUpdateError_.empty()) {
			lastUpdateError_ =
			    "Simulation update failed. Check active physics and camera settings.";
		}
		return false;
	}

	// キャラクターや追従の最終姿勢で問い合わせる。実行中のKinematic速度は変えない。
	auto contactPhysics = physics_;
	if (!contactPhysics.Configure(scene_, true, lastUpdateError_)) {
		return false;
	}

	const auto *physicalWorld = physics_.GetWorld();
	const auto impacts = physicalWorld && seconds >= .000001f
	                         ? physicalWorld->GetFrameContacts()
	                         : std::span<const CollisionContact>{};
	if (!collisions_.Update(scene_, contactPhysics.GetWorld(), impacts)) {
		lastUpdateError_ = "Collision notification shapes or contact count are invalid.";
		return false;
	}
	return true;
}

bool SceneSimulation::AdvanceCameraTransition(
    float seconds, std::optional<CameraTransition> &transition, CameraPose &pose) const {
	if (!transition) {
		return true;
	}
	if (seconds == 0) {
		pose = pose_;
		return true;
	}

	transition->elapsed += seconds;
	if (transition->elapsed >= transition->duration) {
		transition.reset();
		return true;
	}
	const auto t = static_cast<float>(transition->elapsed / transition->duration);
	const auto blend = t * t * (3.f - 2.f * t);
	return SceneCameraUtils::BlendPose(transition->from, pose, blend, pose);
}

struct SceneSimulation::FrameUpdate {
	Scene working;
	decltype(controllers_) controllers;
	decltype(animations_) animations;
	decltype(animationClips_) clips;
	decltype(pendingActionSignals_) clipSignals;
	decltype(motion_) motion;
	std::optional<TriggerWorld> triggers;
	std::vector<TriggerEvent> triggerEvents;
	decltype(physics_) physics;
	decltype(followPoses_) follows;
	decltype(orbitStates_) orbits;
	CollisionWorld scratchWorld;
	FrameRespawns respawns;
	CameraPose pose;
	decltype(cameraTransition_) transition;
	CollisionWorld inputWorld;
	decltype(particles_) particles;
	decltype(animators_) animators;

	FrameUpdate(const SceneSimulation &simulation, float seconds)
	    : controllers(simulation.controllers_),
	      animations(simulation.animations_),
	      clips(simulation.animationClips_),
	      clipSignals(simulation.pendingActionSignals_),
	      motion(simulation.motion_),
	      triggers(seconds > 0 ? std::optional{simulation.triggers_} : std::nullopt),
	      physics(simulation.physics_),
	      follows(simulation.followPoses_),
	      orbits(simulation.orbitStates_),
	      scratchWorld(simulation.world_),
	      pose(simulation.pose_),
	      transition(simulation.cameraTransition_),
	      particles(simulation.particles_),
	      animators(simulation.animators_) {
		working.CopyFrom(simulation.scene_);
	}
};

bool SceneSimulation::FailFrameObject(SceneObjectId id, std::string_view reason,
                                      SceneObjectId *invalidObject) {
	lastUpdateError_ = std::format("{} Object ID: {}.", reason, id);
	if (invalidObject)
		*invalidObject = id;
	return false;
}

bool SceneSimulation::AdvanceFrameMotion(FrameUpdate &frame, float seconds) {
	if (!frame.animations.Advance(frame.working, seconds, lastUpdateError_)) {
		return false;
	}

	if (!AdvanceAnimationClips(frame.working, seconds, frame.clips, frame.clipSignals,
	                           lastUpdateError_))
		return false;

	// 時間を進める更新だけが Trigger の接触履歴とイベントを作り直す。
	if (!frame.motion.Advance(frame.working, seconds, frame.controllers, frame.triggers ? &*frame.triggers : nullptr,
	                    frame.triggers ? &frame.triggerEvents : nullptr))
		return false;
	if (!frame.physics.Advance(frame.working, seconds, lastUpdateError_)) {
		return false;
	}
	return true;
}

bool SceneSimulation::AdvanceFrameCharacter(
    FrameUpdate &frame, SceneObjectId id, const SceneObject &object,
    CharacterController &controller, float seconds, const CharacterInput &input) {
	if (!object.collider || !object.character ||
	    !SynchronizeCharacterCollision(frame.working, id, controller, frame.scratchWorld, frame.physics.GetWorld()) ||
	    !controller.Update(seconds, id == character_ ? input : CharacterInput{}, frame.scratchWorld))
		return false;
	if (object.respawn && object.respawn->HasCrossed(controller.GetPosition()) &&
	    !frame.respawns.Teleport(frame.working, id, controller, spawns_.at(id), frame.scratchWorld)) {
		return false;
	}
	return SceneHierarchy::SetWorldPosition(frame.working, id, controller.GetPosition());
}

bool SceneSimulation::AdvanceFrameObjects(FrameUpdate &frame, float seconds, const SceneControls &controls,
    SceneObjectId *invalidObject) {
	if (const auto found = frame.orbits.find(camera_);
	    found != frame.orbits.end() &&
	    !found->second.Update(seconds, controls.orbit,
	                          *frame.working.FindObject(camera_)->followCamera)) {
		return FailFrameObject(camera_, "Could not update the Orbit Camera.", invalidObject);
	}

	SceneCameraUtils::FollowObstacleCache cameraObstacles(frame.working);
	// 親と追従対象を先に更新する。カメラを親にしたキャラクターも同じ依存順で処理する。
	for (const auto id : updateOrder_) {
		const auto *object = frame.working.FindObject(id);
		if (!object)
			return FailFrameObject(id, "An object in the update order is missing.", invalidObject);
		if (!SceneActivity::IsActive(frame.working, id))
			continue;
		// 親の追従・移動を反映した後も、動的な剛体のワールド姿勢を保持する。
		if (object->HasEnabledRigidBody()) {
			if (!frame.physics.ApplyBodyPose(frame.working, id))
				return FailFrameObject(id, "Could not apply the Rigid Body pose.", invalidObject);
			cameraObstacles.TransformChanged(id);
		}

		if (const auto entry = frame.controllers.find(id); entry != frame.controllers.end()) {
			if (!AdvanceFrameCharacter(frame, id, *object, entry->second, seconds, controls.character))
				return FailFrameObject(id, "Could not update the Character Controller.", invalidObject);
			cameraObstacles.TransformChanged(id);
		}

		if (object->followCamera &&
		    !UpdateFollowCamera(frame.working, id, *object, seconds, frame.respawns.characters,
		                        frame.orbits, frame.follows, cameraObstacles))
			return FailFrameObject(id, "Could not update the Follow Camera.", invalidObject);
	}
	return true;
}

bool SceneSimulation::FinalizeFrame(FrameUpdate &frame, float seconds, SceneObjectId *invalidObject) {
	if (camera_ && (!SceneCameraUtils::GetWorldPose(frame.working, camera_, frame.pose) ||
	                !Camera::IsValidPose(frame.pose)))
		return FailFrameObject(camera_, "Could not resolve the Camera pose.", invalidObject);

	if (!AdvanceCameraTransition(seconds, frame.transition, frame.pose)) {
		return false;
	}

	// 落下復帰の位置を剛体にも反映し、次のフレームで復帰距離を速度に変換しない。
	if (!frame.respawns.characters.empty() && frame.physics.GetWorld() &&
	    !frame.physics.Configure(frame.working, true, lastUpdateError_)) {
		return false;
	}

	if (!SynchronizeCharacterCollisions(frame.working, frame.controllers, frame.physics.GetWorld(),
	                                    character_, frame.scratchWorld, frame.inputWorld)) {
		return false;
	}

	// 落下復帰の瞬間移動経路は検知せず、終点の接触だけ処理する。
	if (frame.triggers && !frame.triggers->Update(frame.working, frame.respawns.movedSubtrees))
		return false;

	if (!frame.particles.Advance(frame.working, seconds, lastUpdateError_))
		return false;
	if (!frame.animators.Advance(frame.working, seconds, lastUpdateError_))
		return false;
	return true;
}

void SceneSimulation::CommitFrame(FrameUpdate &frame) {
	if (frame.triggers) {
		AppendFinalContactEvents(frame.triggerEvents, *frame.triggers);
		// 接触イベントの組み立てまで成功してから、作業中の状態を反映する。
		frameEvents_ = std::move(frame.triggerEvents);
		triggers_ = std::move(*frame.triggers);
	}

	scene_.AdoptValidated(frame.working);
	controllers_.swap(frame.controllers);
	motion_ = std::move(frame.motion);
	animations_ = std::move(frame.animations);
	animationClips_ = std::move(frame.clips);
	pendingActionSignals_.swap(frame.clipSignals);
	particles_ = std::move(frame.particles);
	animators_ = std::move(frame.animators);
	physics_ = std::move(frame.physics);
	world_ = std::move(frame.inputWorld);
	followPoses_ = std::move(frame.follows);
	orbitStates_ = std::move(frame.orbits);
	pose_ = frame.pose;
	cameraTransition_ = frame.transition;

	if (frame.respawns.characters.contains(character_)) {
		++respawnCount_;
	}
}

bool SceneSimulation::Advance(float seconds, const SceneControls &controls,
                              SceneObjectId *invalidObject) {
	assert(playing_ && std::isfinite(seconds) && seconds >= 0);
	lastUpdateError_.clear();
	FrameUpdate frame(*this, seconds);
	if (!AdvanceFrameMotion(frame, seconds) ||
	    !AdvanceFrameObjects(frame, seconds, controls, invalidObject) ||
	    !FinalizeFrame(frame, seconds, invalidObject)) {
		return false;
	}
	CommitFrame(frame);
	return true;
}

std::optional<CharacterRuntimeState>
SceneSimulation::GetCharacterState() const {
	if (!playing_ || character_ == 0) {
		return std::nullopt;
	}

	const auto &controller = controllers_.at(character_);
	SceneObjectId groundObject = 0;

	if (controller.IsGrounded()) {
		controller.FindGroundObject(world_, groundObject);
	}

	return CharacterRuntimeState{character_,
	                             controller.GetVerticalVelocity(),
	                             controller.IsGrounded(),
	                             respawnCount_,
	                             groundObject};
}

namespace {
void ApplyAnimationTrackValue(SceneObject &target, AnimationClipTrack::Property property,
                              const std::array<float, 4> &value) {
	using Property = AnimationClipTrack::Property;
	switch (property) {
	case Property::POSITION:
		target.rectTransform->position = {value[0], value[1]};
		break;
	case Property::SIZE_DELTA:
		target.rectTransform->sizeDelta = {value[0], value[1]};
		break;
	case Property::UI_ROTATION:
		target.rectTransform->rotationDegrees = value[0];
		break;
	case Property::OPACITY:
		if (target.text)
			target.text->color[3] = value[0];
		if (target.image)
			target.image->color[3] = value[0];
		break;
	case Property::TRANSLATION:
		target.transform.translation = {value[0], value[1], value[2]};
		break;
	case Property::ROTATION:
		target.transform.rotation = {value[0], value[1], value[2], value[3]};
		break;
	case Property::SCALE:
		target.transform.scale = {value[0], value[1], value[2]};
		break;
	}
}

/// <summary>
/// キーから求めた値を再生シーンのローカル座標・UIへ適用する
/// </summary>
bool ApplyAnimationClip(Scene &scene, const AnimationClipComponent &clip,
                        double seconds, std::string &error) {
	for (const auto &track : clip.tracks) {
		auto *target = scene.FindObject(track.target);
		if (const auto issue = SceneValidation::InspectAnimationTarget(target, track);
		    !issue.empty()) {
			error = issue;
			return false;
		}

		ApplyAnimationTrackValue(*target, track.property, track.Sample(seconds));
	}

	return true;
}
} // namespace

void SceneSimulation::QueueClipMarkers(const SceneObject &object, SceneObjectId id,
                                       double previous, double current,
                                       std::vector<ActionSignal> &signals) {
	if (!object.triggerActions)
		return;

	const auto &actions = object.triggerActions->actions;
	std::vector<std::size_t> markers;
	for (std::size_t i = 0; i < actions.size(); ++i) {
		const auto &action = actions[i];
		if (action.event == TriggerAction::Event::ANIMATION_CLIP_MARKER &&
		    action.clipTime > previous && action.clipTime <= current)
			markers.push_back(i);
	}

	// 同じ時刻のマーカーは Trigger Actions に並んでいる順に通知する。
	std::ranges::stable_sort(markers, {}, [&](std::size_t index) {
		return actions[index].clipTime;
	});
	std::ranges::transform(markers, std::back_inserter(signals), [id](std::size_t index) {
		return ActionSignal{id, TriggerAction::Event::ANIMATION_CLIP_MARKER, 0, index};
	});
}

void SceneSimulation::ApplyClipPauses(const std::map<SceneObjectId, bool> &pauses) {
	for (const auto &[id, paused] : pauses) {
		if (const auto playing = animationClips_.find(id);
		    playing != animationClips_.end())
			playing->second.paused = paused;
	}
}

bool SceneSimulation::QueueWrappedClipMarkers(
    const SceneObject &object, SceneObjectId id, double previous,
    double elapsed, double current, std::vector<ActionSignal> &signals,
    std::string &error) {
	if (!object.triggerActions ||
	    std::ranges::none_of(object.triggerActions->actions, [](const auto &action) {
		    return action.event == TriggerAction::Event::ANIMATION_CLIP_MARKER;
	    }))
		return true;

	const double duration = object.animationClip->duration;
	// 極端に短いクリップのマーカーで、1更新の処理量が膨らまないようにする。
	const double completed = std::floor(elapsed / duration);
	if (completed > kMaximumDelayedTriggerActions) {
		error = "Too many Animation Clip loops crossed in one update.";
		return false;
	}

	QueueClipMarkers(object, id, previous, duration, signals);
	for (std::size_t loop = 1; loop < static_cast<std::size_t>(completed); ++loop)
		QueueClipMarkers(object, id, -1, duration, signals);
	QueueClipMarkers(object, id, -1, current, signals);
	return true;
}

bool SceneSimulation::PlayAnimationClip(SceneObjectId id, std::string &error,
                                         bool queueStartMarkers) {
	const auto *object = scene_.FindObject(id);
	if (!object || !object->animationClip || !object->animationClip->IsValid() ||
	    !SceneActivity::IsActive(scene_, id)) {
		error = "Play Animation Clip requires an active target Animation Clip.";
		return false;
	}

	const auto &clip = *object->animationClip;
	if (std::ranges::any_of(clip.tracks, &AnimationClipTrack::IsTransform)) {
		Scene candidate;
		candidate.CopyFrom(scene_);
		if (!ApplyAnimationClip(candidate, clip, 0, error) ||
		    !SynchronizeSceneChanges(candidate, {}, error, nullptr))
			return false;
	} else if (!ApplyAnimationClip(scene_, clip, 0, error)) {
		return false;
	}

	animationClips_[id] = {};
	// 姿勢の同期で物体が入れ替わるため、マーカーは反映後の物体から読む。
	if (queueStartMarkers)
		QueueClipMarkers(*scene_.FindObject(id), id, -1, 0,
		                 pendingActionSignals_);
	return true;
}

bool SceneSimulation::AdvanceAnimationClips(
    Scene &scene, float seconds, std::map<SceneObjectId, AnimationClipPlayback> &clips,
    std::vector<ActionSignal> &signals, std::string &error) {
	if (seconds <= 0)
		return true;

	for (auto it = clips.begin(); it != clips.end();) {
		const auto id = it->first;
		const auto *object = scene.FindObject(id);
		if (!object || !object->animationClip || !SceneActivity::IsActive(scene, id)) {
			it = clips.erase(it);
			continue;
		}

		auto &playback = it->second;
		if (playback.paused) {
			++it;
			continue;
		}

		const auto &clip = *object->animationClip;
		const double duration = clip.duration;
		// ループするTransform Animationと同じように、大きな更新での姿勢の飛びを抑える。
		const double elapsed = playback.seconds +
		    (clip.loop ? (std::min)(seconds, .1f) : seconds);
		const double time = clip.loop ? std::fmod(elapsed, duration)
		                              : (std::min)(elapsed, duration);
		if (!ApplyAnimationClip(scene, clip, time, error))
			return false;

		if (clip.loop && elapsed >= duration) {
			if (!QueueWrappedClipMarkers(*object, id, playback.seconds, elapsed,
			                            time, signals, error))
				return false;
		} else {
			QueueClipMarkers(*object, id, playback.seconds, time, signals);
		}

		if (!clip.loop && time >= duration) {
			signals.push_back({id, TriggerAction::Event::ANIMATION_CLIP_FINISHED});
			it = clips.erase(it);
		} else {
			playback.seconds = time;
			++it;
		}
	}

	return true;
}
