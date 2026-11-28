#include "gameplay/SceneSimulation.h"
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
#include <cmath>
#include <exception>
#include <format>
#include <limits>
#include <map>
#include <set>
#include <string_view>

namespace {
struct FollowTargetPose {
	CameraPose pose;
	bool orbiting;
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

std::string AddDestinationContext(std::string error,
                                  const std::filesystem::path &path) {
	error += "\nDestination scene: " + PathUtils::ToUtf8(path);
	return error;
}

std::string DescribeSceneStartFailure(
    const Scene &destination, SceneObjectId objectId, std::string error,
    std::optional<SceneSimulation::FailedSceneDestination> &failure) {
	if (!failure)
		return error;
	if (destination.Contains(objectId)) {
		failure->objectId = objectId;
		failure->scriptPath = SceneScripts::FindFailedScript(destination, objectId, error);
	}
	return AddDestinationContext(std::move(error), failure->path);
}

void AppendFinalContactEvents(std::vector<TriggerEvent> &motionEvents,
                              const TriggerWorld &triggers) {
	for (const auto &event : triggers.GetEvents()) {
		// 移動中に通知済みの接触には、フレーム終端の継続通知を重ねない。
		if (event.type == TriggerEvent::Type::STAY &&
		    std::ranges::any_of(motionEvents, [&](const auto &prior) {
			    return prior.contact == event.contact;
		    }))
			continue;
		motionEvents.push_back(event);
	}
}

bool AdvanceCharacter(const Scene &scene, SceneObjectId id, const SceneObject &object,
                       CharacterController &controller, CollisionWorld &world,
                       const RigidBodyWorld *physics, float seconds,
                       const CharacterInput &input) {
	SceneWorldTransform transform;
	return object.collider && object.character &&
	       world.RebuildExcludingSubtree(scene, id, nullptr, physics) &&
	       SceneHierarchy::GetWorldTransform(scene, id, transform) &&
	       controller.SynchronizeWorldMatrix(transform.matrix, world) &&
	       controller.Update(seconds, input, world);
}

bool SynchronizeCharacterCollisions(
    const Scene &scene, std::map<SceneObjectId, CharacterController> &controllers,
    const RigidBodyWorld *physics, SceneObjectId inputCharacter,
    CollisionWorld &scratch, CollisionWorld &inputWorld) {
	for (auto &[id, controller] : controllers) {
		SceneWorldTransform transform;
		if (!scratch.RebuildExcludingSubtree(scene, id, nullptr, physics) ||
		    !SceneHierarchy::GetWorldTransform(scene, id, transform) ||
		    !controller.SynchronizeWorldMatrix(transform.matrix, scratch)) {
			return false;
		}
		if (id == inputCharacter) {
			inputWorld = std::move(scratch);
		}
	}
	return inputCharacter || inputWorld.Rebuild(scene, {}, nullptr, physics);
}

void ClearPrefabLinks(Scene &scene) {
	for (const auto &entry : scene.GetObjects())
		scene.FindObject(entry.first)->prefabLink.reset();
}

SceneObjectId SelectInputCharacter(const Scene &scene, SceneObjectId previous = 0) {
	SceneObjectId first = 0, enabled = 0;
	bool previousActive = false;
	for (const auto &[id, object] : scene.GetObjects()) {
		if (!object.character || !SceneActivity::IsActive(scene, id))
			continue;
		if (object.character->preferredInputTarget)
			return id;
		if (!first)
			first = id;
		if (!enabled && object.character->inputEnabled)
			enabled = id;
		previousActive |= id == previous;
	}
	return previousActive ? previous : enabled ? enabled : first;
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
	SceneObjectId arrival = 0;
	const auto character = SelectInputCharacter(scene);

	for (const auto &[id, object] : scene.GetObjects()) {
		if (object.tag != tag || !SceneActivity::IsActive(scene, id))
			continue;
		if (arrival) {
			error = std::format(
			    "Arrival Tag '{}' matches multiple active objects.", tag);
			invalidObject = id;
			return false;
		}
		arrival = id;
	}

	if (!arrival) {
		error = std::format(
		    "Arrival Tag '{}' has no active object in the destination scene.",
		    tag);
		return false;
	}

	if (!character) {
		error = "A tagged arrival requires an active Character Controller.";
		return false;
	}

	DirectX::XMFLOAT3 position;
	if (!SceneHierarchy::GetWorldPosition(scene, arrival, position)) {
		error = "Could not resolve the world position of the Arrival Tag.";
		invalidObject = arrival;
		return false;
	}
	if (!SceneHierarchy::SetWorldPosition(scene, character, position)) {
		error = "The destination Character Controller cannot be placed at the "
		        "Arrival Tag.";
		invalidObject = character;
		return false;
	}

	return true;
}
} // namespace

bool SceneSimulation::Start(const Scene &source, std::string &error,
                            const CameraPose &fallbackPose,
                            SceneObjectId *invalidObject,
                            std::string_view initialScriptData) {
	return StartScene(source, error, fallbackPose, invalidObject, false,
	                  initialScriptData);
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
		                       false);
	} catch (const std::exception &exception) {
		error = exception.what();
		return false;
	}
}

bool SceneSimulation::StartScene(const Scene &source, std::string &error,
                                 const CameraPose &fallbackPose,
                                 SceneObjectId *invalidObject,
                                 bool preserveSharedData,
                                 std::string_view initialScriptData) {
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

		auto initialScene = restartSource_;

		if (&source != initialScene.get()) {
			auto snapshot = std::make_shared<Scene>();
			snapshot->CopyFrom(source);
			ClearPrefabLinks(*snapshot);
			initialScene = std::move(snapshot);
		}

		SceneSimulation working;
		working.restartSource_ = initialScene;
		if (preserveSharedData) {
			working.loadedScenePath_ = loadedScenePath_;
		}
		working.preparePrefabResources_ = preparePrefabResources_;
		working.loadAnimatorModel_ = loadAnimatorModel_;
		working.rigidBodyGravity_ = rigidBodyGravity_;
		working.sharedScriptData_ =
		    preserveSharedData ? std::string_view(sharedScriptData_)
		                       : initialScriptData;
		Scene candidate;
		candidate.CopyFrom(*initialScene);
		if (!working.Configure(candidate, error, fallbackPose,
		                       invalidObject, false)) {
			return false;
		}

		std::vector<SceneObjectId> autoplay;
		for (const auto &[id, object] : working.scene_.GetObjects()) {
			if (object.animationClip && object.animationClip->playOnStart &&
			    SceneActivity::IsActive(working.scene_, id))
				autoplay.push_back(id);
		}

		for (const auto id : autoplay) {
			if (!working.PlayAnimationClip(id, error)) {
				if (invalidObject)
					*invalidObject = id;
				return false;
			}
		}

		if (!working.ApplyScripts(0, CharacterInput{}, true, error,
		                          invalidObject))
			return false;

		if (!working.triggers_.Reset(working.scene_)) {
			error = "Initial Script trigger shapes are invalid.";
			return false;
		}

		const auto events = working.triggers_.GetEvents();
		working.frameEvents_.assign(events.begin(), events.end());

		if (!working.ApplyTriggerActions(error, invalidObject)) {
			return false;
		}

		working.scripts_.QueueTriggers(working.frameEvents_);
		working.audioRevision_ = audioRevision_ + 1;
		working.sceneRevision_ = sceneRevision_ + 1;
		Adopt(working);
		scripts_.FlushLogs();
		return true;
	} catch (const std::exception &exception) {
		error = exception.what();
		return false;
	}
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
		Scene working;
		working.CopyFrom(scene_);
		std::set<SceneObjectId> seen;
		bool changed = false;

		for (const auto &change : changes) {
			auto *object = working.FindObject(change.objectId);

			if (!object || !seen.insert(change.objectId).second) {
				error = "Activity changes require unique, existing object IDs.";

				if (invalidObject) {
					*invalidObject = change.objectId;
				}

				return false;
			}

			changed |= object->active != change.active;
			object->active = change.active;
		}

		if (!changed) {
			return true;
		}

		SceneSimulation next;
		next.CopyFrom(*this);

		if (!next.Configure(working, error, next.fallbackPose_, invalidObject,
		                    true)) {
			return false;
		}

		const auto events = next.triggers_.GetEvents();
		next.frameEvents_.assign(events.begin(), events.end());
		next.QueueActionSignals(events, next.pendingActionSignals_);
		Adopt(next);
		return true;
	} catch (const std::exception &exception) {
		error = exception.what();
		return false;
	}
}

bool SceneSimulation::Configure(Scene &working, std::string &error,
                                const CameraPose &fallbackPose,
                                SceneObjectId *invalidObject, bool preserve,
                                bool deferTriggerUpdate) {
	if (invalidObject) {
		*invalidObject = 0;
	}

	try {
		error.clear();
		auto animations = animations_;
		if (!animations.Configure(working, preserve, error, invalidObject))
			return false;

		const auto fail = [&](SceneObjectId id, std::string_view reason) {
			const auto *object = working.FindObject(id);
			error = std::format(
			    "{} Object: \"{}\" (ID {}).", reason,
			    object && !object->name.empty() ? object->name : "Object", id);
			if (invalidObject) {
				*invalidObject = id;
			}

			return false;
		};
		std::vector<SceneObjectId> order;

		if (!SceneCameraUtils::GetUpdateOrder(working, order, error,
		                                      invalidObject)) {
			return false;
		}

		std::map<SceneObjectId, FollowCameraOrbit> orbits;

		for (const auto id : order) {
			const auto &object = *working.FindObject(id);

			if (!object.followCamera || !object.followCamera->orbit.enabled) {
				continue;
			}

			const auto found = orbitStates_.find(id);

			if (preserve && found != orbitStates_.end()) {
				orbits.emplace(id, found->second);
			} else if (SceneActivity::IsActive(working, id) &&
			           !orbits[id].Initialize(*object.followCamera)) {
				return fail(id, "Orbit Camera settings are invalid.");
			}
		}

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
			for (const auto id : order) {
				const auto &object = *working.FindObject(id);

				if (!SceneActivity::IsActive(working, id) ||
				    !object.followCamera || followPoses_.contains(id)) {
					continue;
				}

				DirectX::XMFLOAT3 target;

				if (!SceneHierarchy::GetWorldPosition(
				        working, object.followCamera->target, target)) {
					return fail(id,
					            "Follow Camera target transform is invalid.");
				}

				auto pose = MakeFollowTargetPose(orbits, id, target, *object.followCamera).pose;
				if (!obstacles.AvoidObstacles(id, pose) ||
				    !SceneCameraUtils::ApplyWorldPose(working, id, pose)) {
					return fail(
					    id, "The newly active Follow Camera pose is invalid.");
				}
				obstacles.TransformChanged(id);
			}
		}

		for (const auto &[id, object] : working.GetObjects()) {
			if (object.animationClip && object.animationClip->usesAsset) {
				AnimationClipComponent resolved;
				std::string issue;
				if (!AnimationClipAsset::Resolve(*object.animationClip, resolved, issue))
					return fail(id, issue);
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

		const auto *previousInput = preserve ? scene_.FindObject(character_) : nullptr;
		const auto previous = previousInput && previousInput->character &&
		                      !previousInput->character->preferredInputTarget ? character_ : 0;
		const auto character = SelectInputCharacter(working, previous);
		const auto camera = SceneCameraUtils::FindPrimary(working);

		auto physics = preserve ? physics_ : ScenePhysics{rigidBodyGravity_};
		if (!physics.Configure(working, preserve, error, invalidObject))
			return false;
		auto world = preserve ? world_ : CollisionWorld{};
		std::map<SceneObjectId, CharacterController> controllers;
		std::map<SceneObjectId, DirectX::XMFLOAT3> spawns;
		for (const auto &[id, object] : working.GetObjects()) {
			if (!object.character || !SceneActivity::IsActive(working, id))
				continue;
			SceneObjectId invalidCollider = 0;
			auto characterWorld = world;
			if (!characterWorld.RebuildExcludingSubtree(working, id, &invalidCollider, physics.GetWorld()))
				return fail(invalidCollider ? invalidCollider : id, "Character collision world is invalid.");

			auto &controller = controllers[id];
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
				return fail(id, "The character overlaps a collider or has an invalid world transform.");

			auto &spawn = spawns[id];
			spawn = continuing ? spawns_.at(id) : transform.GetPosition();
			if (object.respawn) {
				const auto &settings = *object.respawn;
				if (!settings.useStartPosition)
					spawn = settings.position;
				auto placement = controller;
				if (!settings.IsSafe(spawn) ||
				    (!continuing && !settings.IsSafe(transform.GetPosition())) ||
				    !placement.Teleport(spawn, characterWorld))
					return fail(id, "The character and its respawn point must be on the safe side of "
					                "the respawn boundary and outside solid colliders.");
			}

			if (id == character)
				world = std::move(characterWorld);
		}
		if (!character && !world.Rebuild(working, {}, nullptr, physics.GetWorld()))
			return fail(0, "Collider cannot be represented at its world transform.");

		std::map<SceneObjectId, CameraPose> follows;
		SceneCameraUtils::FollowObstacleCache initialObstacles(working);

		for (const auto id : order) {
			const auto &object = *working.FindObject(id);

			if (!SceneActivity::IsActive(working, id) || !object.followCamera) {
				continue;
			}

			if (preserve) {
				const auto found = followPoses_.find(id);

				if (found != followPoses_.end()) {
					follows.emplace(id, found->second);
					continue;
				}
			}

			DirectX::XMFLOAT3 target;
			if (!SceneHierarchy::GetWorldPosition(
			        working, object.followCamera->target, target)) {
				return fail(id, "Follow Camera target transform is invalid.");
			}

			auto pose = MakeFollowTargetPose(orbits, id, target, *object.followCamera).pose;
			if (!initialObstacles.AvoidObstacles(id, pose)) {
				return fail(id, "Follow Camera pose is invalid.");
			}

			follows.emplace(id, pose);
		}

		auto pose = fallbackPose;

		if (camera) {
			if (!SceneCameraUtils::GetWorldPose(working, camera, pose)) {
				return fail(camera, "Camera world transform is invalid.");
			}

		}

		const auto lens = camera ? working.FindObject(camera)->camera->settings
		                         : CameraSettings{};
		if (!Camera::IsValidPose(pose) || !lens.IsValid()) {
			return fail(camera, "Camera pose or projection is invalid.");
		}

		TriggerWorld triggers;
		if (!deferTriggerUpdate) {
			if (preserve)
				triggers = triggers_;
			if (preserve ? !triggers.Update(working) : !triggers.Reset(working))
				return fail(0, "Trigger world shapes or hierarchy are invalid.");
		}

		auto particles = particles_;
		if (!particles.Configure(working, preserve, error, invalidObject))
			return false;
		auto motion = motion_;
		if (!motion.Configure(working, preserve))
			return fail(0, "Motion Path settings are invalid.");
		auto scripts = scripts_;
		if (!scripts.Configure(working, preserve, error, invalidObject))
			return false;
		auto ui = preserve ? ui_ : SceneUI{};
		if (!ui.Refresh(working, error))
			return false;
		if (preparePrefabResources_ &&
		    !preparePrefabResources_(scripts.GetPrefabScenes(), error))
			return false;
		auto animators = animators_;
		if (!animators.Configure(working, preserve, error, invalidObject,
		                         loadAnimatorModel_, scripts.GetPrefabScenes()))
			return false;
		// 全候補が有効な場合だけ確定し、失敗時は再生シーンと実行状態をすべて保持する。
		scene_.AdoptValidated(working);
		world_ = std::move(world);
		if (!deferTriggerUpdate)
			triggers_ = std::move(triggers);
		controllers_.swap(controllers);
		motion_ = std::move(motion);
		animations_ = std::move(animations);
		particles_ = std::move(particles);
		animators_ = std::move(animators);
		physics_ = std::move(physics);
		scripts_ = std::move(scripts);
		ui_ = std::move(ui);
		const bool sameInputTarget = preserve && character && character == character_;
		character_ = character;
		if (!preserve || camera != camera_)
			cameraTransition_.reset();
		camera_ = camera;
		updateOrder_ = std::move(order);
		followPoses_ = std::move(follows);
		orbitStates_ = std::move(orbits);
		cameraSettings_ = lens;
		spawns_.swap(spawns);

		if (!sameInputTarget) {
			respawnCount_ = 0;
		}

		if (!cameraTransition_)
			pose_ = pose;
		fallbackPose_ = fallbackPose;
		playing_ = true;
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
	restartSource_.reset();
	loadedScenePath_.reset();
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
                             std::span<const GameActionBinding> destinationBindings) {
	failedDestination_.reset();
	if (invalidObject) {
		*invalidObject = 0;
	}

	if (!playing_ || !std::isfinite(seconds) || seconds < 0 ||
	    !cameraInput.IsValid() || !uiInput.IsValid() ||
	    !GameActionState::IsValid(actions)) {
		lastUpdateError_ =
		    "Start Play and use a finite, non-negative simulation time.";
		return false;
	}
	try {
		if (quitRequested_)
			return true;
		if (seconds == 0) {
			if (!gamePaused_ && !Advance(seconds, input, cameraInput)) {
				lastUpdateError_ = "The zero-time simulation update failed.";
				return false;
			}

			ui_.Cancel();
			lastUpdateError_.clear();
			return true;
		}

		if (pendingScene_) {
			return ApplyPendingScene(destinationBindings);
		}

		SceneSimulation working;
		working.CopyFrom(*this);
		working.audioActions_.clear();

		if (audioRevision_ == (std::numeric_limits<std::uint64_t>::max)()) {
			lastUpdateError_ =
			    "The simulation audio revision limit was reached.";
			return false;
		}

		if (!working.UpdateFrame(seconds, input, cameraInput, uiInput, actions, invalidObject)) {
			lastUpdateError_ = std::move(working.lastUpdateError_);
			return false;
		}

		working.lastUpdateError_.clear();
		working.audioRevision_ = audioRevision_ + 1;
		Adopt(working);
		scripts_.FlushLogs();
		return true;
	} catch (const std::exception &exception) {
		lastUpdateError_ = exception.what();
		return false;
	}
}

bool SceneSimulation::UpdateFrame(
    float seconds, const CharacterInput &input, const OrbitCameraInput &cameraInput,
    const UIInput &uiInput, std::span<const GameActionState> actions,
    SceneObjectId *invalidObject) {
	std::string uiError;

	if (!ui_.Update(scene_, uiInput, uiError)) {
		lastUpdateError_ = std::move(uiError);
		return false;
	}

	const bool paused = gamePaused_;
	const bool navigationCaptured = uiInput.capturesGameplay && ui_.ConsumesNavigation();
	const bool pointerCaptured = uiInput.capturesGameplay && ui_.ConsumesPointer();
	const auto controls = paused || navigationCaptured
	                          ? CharacterInput{}
	                          : input;
	const auto orbit =
	    (navigationCaptured || pointerCaptured)
	        ? OrbitCameraInput{}
	        : cameraInput;
	if (paused) {
		frameEvents_.clear();
		collisions_.ClearEvents();
	} else if (!AdvanceAndCollectCollisions(seconds, controls, orbit)) {
		return false;
	}

	std::string error;
	const bool uiConsumesInput = navigationCaptured || pointerCaptured;
	if (!ApplyTriggerActions(error, nullptr, controls.interactPressed, actions, seconds, uiConsumesInput)) {
		lastUpdateError_ = std::move(error);
		return false;
	}

	std::vector<GameActionState> scriptActions(actions.begin(), actions.end());
	if (uiConsumesInput) {
		for (auto &action : scriptActions) {
			action.down = action.pressed = action.released = false;
			action.value = 0;
		}
	}

	auto scriptViewport = uiInput;
	// UIがポインターを使用した更新では、同じクリックを3D操作へ渡さない。
	scriptViewport.pointerValid &= !pointerCaptured;
	SceneObjectId scriptObject = 0;
	if (!ApplyScripts(paused ? 0.f : seconds, controls, false,
	                          error, &scriptObject, scriptActions,
	                          &scriptViewport)) {
		if (invalidObject) {
			*invalidObject = scriptObject;
		}
		lastUpdateError_ = std::move(error);
		return false;
	}
	if (!ui_.Refresh(scene_, error)) {
		lastUpdateError_ = std::move(error);
		return false;
	}
	return true;
}

bool SceneSimulation::PrepareSceneDestination(
    Scene &destination, const std::filesystem::path &path, std::string_view arrivalTag,
    std::span<const GameActionBinding> destinationBindings) {
	std::string error;
	failedDestination_ = FailedSceneDestination{path, 0, {}};
	if (!SceneSerializer::Load(destination, path, &error)) {
		lastUpdateError_ = "Could not load destination scene: " +
		                   PathUtils::ToUtf8(path) + "\n" + error;
		return false;
	}

	if (const auto issue = SceneValidation::FindFirstInputIssue(destination, destinationBindings)) {
		failedDestination_->objectId = issue->objectId;
		lastUpdateError_ = AddDestinationContext(issue->message, path);
		return false;
	}

	if (!PlaceSceneArrival(destination, arrivalTag,
	                       error, failedDestination_->objectId)) {
		lastUpdateError_ = AddDestinationContext(std::move(error), path);
		return false;
	}
	return true;
}

bool SceneSimulation::ApplyPendingScene(
    std::span<const GameActionBinding> destinationBindings) {
	const auto &request = *pendingScene_;
	Scene destination;
	std::string error;

	if (!request.restart &&
	    !PrepareSceneDestination(destination, request.path, request.arrivalTag,
	                             destinationBindings)) {
		return false;
	}

	const auto &source =
	    request.restart ? *restartSource_ : destination;
	SceneSimulation destinationSimulation;
	destinationSimulation.CopyFrom(*this);
	if (!request.restart) {
		destinationSimulation.loadedScenePath_ =
		    std::make_shared<const std::filesystem::path>(request.path);
	}

	SceneObjectId destinationObject = 0;
	if (!destinationSimulation.StartScene(source, error, fallbackPose_,
	                                      &destinationObject, true)) {
		lastUpdateError_ = DescribeSceneStartFailure(
		    destination, destinationObject, std::move(error), failedDestination_);
		return false;
	}

	Adopt(destinationSimulation);
	return true;
}

bool SceneSimulation::AdvanceAndCollectCollisions(
    float seconds, const CharacterInput &input,
    const OrbitCameraInput &cameraInput) {
	if (!Advance(seconds, input, cameraInput)) {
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

bool SceneSimulation::Advance(float seconds, const CharacterInput &input,
                              const OrbitCameraInput &cameraInput) {
	if (!playing_ || !std::isfinite(seconds) || seconds < 0)
		return false;
	lastUpdateError_.clear();

	try {
		Scene working;
		working.CopyFrom(scene_);
		auto controllers = controllers_;
		auto animations = animations_;
		std::string animationError;

		if (!animations.Advance(working, seconds, animationError)) {
			lastUpdateError_ = std::move(animationError);
			return false;
		}

		auto clips = animationClips_;
		auto clipSignals = pendingActionSignals_;
		if (!AdvanceAnimationClips(working, seconds, clips, clipSignals,
		                           lastUpdateError_))
			return false;

		auto motion = motion_;
		std::optional<TriggerWorld> triggers;
		std::vector<TriggerEvent> motionEvents;
		if (seconds > 0)
			triggers = triggers_;
		if (!motion.Advance(working, seconds, controllers, triggers ? &*triggers : nullptr,
		                    triggers ? &motionEvents : nullptr))
			return false;
		auto physics = physics_;
		std::string physicsError;

		if (!physics.Advance(working, seconds, physicsError)) {
			lastUpdateError_ = std::move(physicsError);
			return false;
		}

		auto follows = followPoses_;
		auto orbits = orbitStates_;
		if (const auto found = orbits.find(camera_);
		    found != orbits.end() &&
		    !found->second.Update(seconds, cameraInput,
		                          *working.FindObject(camera_)->followCamera)) {
			return false;
		}

		auto world = world_;
		std::vector<SceneObjectId> respawnedBranches;
		std::set<SceneObjectId> respawned;
		SceneCameraUtils::FollowObstacleCache cameraObstacles(working);
		// 親と追従対象を先に更新する。カメラを親にしたキャラクターも同じ依存順で処理する。
		for (const auto id : updateOrder_) {
			const auto *object = working.FindObject(id);
			if (!object)
				return false;
			if (!SceneActivity::IsActive(working, id))
				continue;
			// 親の追従・移動を反映した後も、動的な剛体のワールド姿勢を保持する。
			if (object->rigidBody && object->rigidBody->enabled) {
				const auto *physicalWorld = physics.GetWorld();
				const auto state =
				    physicalWorld ? physicalWorld->GetState(id) : std::nullopt;
				if (!state || !SceneHierarchy::SetWorldPose(
				                  working, id, state->transform.translation,
				                  state->transform.rotation))
					return false;
				cameraObstacles.TransformChanged(id);
			}

			if (const auto entry = controllers.find(id); entry != controllers.end()) {
				auto &next = entry->second;
				if (!AdvanceCharacter(working, id, *object, next, world,
				                      physics.GetWorld(), seconds,
				                      id == character_ ? input : CharacterInput{}))
					return false;
				if (object->respawn && object->respawn->HasCrossed(next.GetPosition())) {
					if (!next.Teleport(spawns_.at(id), world))
						return false;
					std::vector<SceneObjectId> ignored;
					if (!SceneHierarchy::GetSubtree(working, id, ignored)) {
						return false;
					}
					respawned.insert(id);
					respawnedBranches.insert(respawnedBranches.end(), ignored.begin(), ignored.end());
				}
				if (!SceneHierarchy::SetWorldPosition(working, id, next.GetPosition()))
					return false;
				cameraObstacles.TransformChanged(id);
			}

			if (object->followCamera &&
			    !UpdateFollowCamera(working, id, *object, seconds, respawned,
			                        orbits, follows, cameraObstacles))
				return false;
		}

		auto pose = pose_;

		if (camera_) {
			if (!SceneCameraUtils::GetWorldPose(working, camera_, pose))
				return false;
			if (!Camera::IsValidPose(pose))
				return false;
		}

		auto transition = cameraTransition_;

		if (transition && seconds == 0) {
			pose = pose_;
		} else if (transition) {
			transition->elapsed += seconds;

			if (transition->elapsed >= transition->duration) {
				transition.reset();
			} else {
				const auto t = static_cast<float>(transition->elapsed /
				                                  transition->duration);
				const auto blend = t * t * (3.f - 2.f * t);
				if (!SceneCameraUtils::BlendPose(transition->from, pose, blend,
				                                 pose))
					return false;
			}
		}

		// 落下復帰の位置を剛体にも反映し、次のフレームで復帰距離を速度に変換しない。
		if (!respawned.empty() && physics.GetWorld() &&
		    !physics.Configure(working, true, lastUpdateError_)) {
			return false;
		}

		CollisionWorld inputWorld;
		if (!SynchronizeCharacterCollisions(working, controllers, physics.GetWorld(),
		                                    character_, world, inputWorld)) {
			return false;
		}

		// 落下復帰の瞬間移動経路は検知せず、終点の接触だけ処理する。
		if (seconds > 0 && !triggers->Update(working, respawnedBranches))
			return false;

		auto particles = particles_;
		if (!particles.Advance(working, seconds, lastUpdateError_))
			return false;
		auto animators = animators_;
		if (!animators.Advance(working, seconds, lastUpdateError_))
			return false;

		if (triggers) {
			AppendFinalContactEvents(motionEvents, *triggers);
			frameEvents_ = std::move(motionEvents);
			triggers_ = std::move(*triggers);
		}

		scene_.AdoptValidated(working);
		controllers_.swap(controllers);
		motion_ = std::move(motion);
		animations_ = std::move(animations);
		animationClips_ = std::move(clips);
		pendingActionSignals_.swap(clipSignals);
		particles_ = std::move(particles);
		animators_ = std::move(animators);
		physics_ = std::move(physics);
		world_ = std::move(inputWorld);
		followPoses_ = std::move(follows);
		orbitStates_ = std::move(orbits);
		pose_ = pose;
		cameraTransition_ = transition;

		if (respawned.contains(character_)) {
			++respawnCount_;
		}

		return true;
	} catch (const std::exception &) {
		return false;
	}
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
/// <summary>
/// キーから求めた値を再生シーンのローカル座標・UIへ適用する
/// </summary>
bool ApplyAnimationClip(Scene &scene, const AnimationClipComponent &clip,
                        double seconds, std::string &error) {
	for (const auto &track : clip.tracks) {
		auto *target = scene.FindObject(track.target);
		if (!target || !target->CanAnimate(track)) {
			error = "Animation Clip target is missing a required component or "
			        "has another transform controller.";
			return false;
		}

		const auto value = track.Sample(seconds);
		switch (track.property) {
		case AnimationClipTrack::Property::POSITION:
			target->rectTransform->position = {value[0], value[1]};
			break;
		case AnimationClipTrack::Property::SIZE_DELTA:
			target->rectTransform->sizeDelta = {value[0], value[1]};
			break;
		case AnimationClipTrack::Property::UI_ROTATION:
			target->rectTransform->rotationDegrees = value[0];
			break;
		case AnimationClipTrack::Property::OPACITY:
			if (target->text)
				target->text->color[3] = value[0];
			if (target->image)
				target->image->color[3] = value[0];
			break;
		case AnimationClipTrack::Property::TRANSLATION:
			target->transform.translation = {value[0], value[1], value[2]};
			break;
		case AnimationClipTrack::Property::ROTATION:
			target->transform.rotation = {value[0], value[1], value[2], value[3]};
			break;
		case AnimationClipTrack::Property::SCALE:
			target->transform.scale = {value[0], value[1], value[2]};
			break;
		}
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

	std::stable_sort(markers.begin(), markers.end(), [&](auto a, auto b) {
		return actions[a].clipTime < actions[b].clipTime;
	});
	for (const auto index : markers)
		signals.push_back({id, TriggerAction::Event::ANIMATION_CLIP_MARKER, 0, index});
}

bool SceneSimulation::PlayAnimationClip(SceneObjectId id, std::string &error,
                                         bool queueStartMarkers) {
	const auto *object = scene_.FindObject(id);
	if (!object || !object->animationClip || !object->animationClip->IsValid() ||
	    !SceneActivity::IsActive(scene_, id)) {
		error = "Play Animation Clip requires an active target Animation Clip.";
		return false;
	}

	if (std::ranges::any_of(object->animationClip->tracks,
	                       &AnimationClipTrack::IsTransform)) {
		Scene candidate;
		candidate.CopyFrom(scene_);
		if (!ApplyAnimationClip(candidate, *object->animationClip, 0, error) ||
		    !SynchronizeSceneChanges(candidate, {}, error, nullptr))
			return false;
	} else if (!ApplyAnimationClip(scene_, *object->animationClip, 0, error)) {
		return false;
	}

	animationClips_[id] = {};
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
			QueueClipMarkers(*object, id, playback.seconds, duration, signals);
			const bool hasMarkers = object->triggerActions &&
			    std::ranges::any_of(object->triggerActions->actions, [](const auto &action) {
				    return action.event == TriggerAction::Event::ANIMATION_CLIP_MARKER;
			    });
			if (hasMarkers) {
				// 極端に短いクリップのマーカーで、1更新の処理量が膨らまないようにする。
				const double completed = std::floor(elapsed / duration);
				if (completed > kMaximumDelayedTriggerActions) {
					error = "Too many Animation Clip loops crossed in one update.";
					return false;
				}

				for (std::size_t loop = 1; loop < static_cast<std::size_t>(completed); ++loop)
					QueueClipMarkers(*object, id, -1, duration, signals);
				QueueClipMarkers(*object, id, -1, time, signals);
			}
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
