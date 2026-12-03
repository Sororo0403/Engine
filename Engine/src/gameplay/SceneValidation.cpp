#include "gameplay/SceneValidation.h"
#include "animation/AnimationClipAsset.h"
#include "gameplay/ScenePhysics.h"
#include "ui/CanvasLayout.h"

#include "gameplay/CharacterController.h"
#include "gameplay/GameActionBinding.h"
#include "gameplay/SceneCameraUtils.h"
#include "graphics/camera/Camera.h"
#include "math/TransformUtils.h"
#include "physics/ColliderUtils.h"
#include "physics/CollisionWorld.h"
#include "scene/Scene.h"
#include "scene/SceneActivity.h"
#include "scene/SceneAudio.h"
#include "scene/SceneHierarchy.h"
#include "scene/SceneLighting.h"
#include <algorithm>
#include <format>
#include <map>
#include <optional>
#include <utility>
#include <string_view>

namespace {
void InspectLighting(const Scene &scene, const SceneHierarchy::WorldTransforms &transforms,
                     const SceneActivity::States &active, const auto &add) {
	std::vector<PointLightData> lights;
	std::string lightError;
	SceneObjectId invalidLight = 0;
	DirectionalLightsData directionalLights;
	ShadowSettings shadows;
	if (!SceneLighting::CollectDirectionalLights(scene, transforms, active,
	                                             DirectionalLightsData::kDefaultAmbient, directionalLights,
	                                             shadows, lightError, &invalidLight)) {
		add(invalidLight, lightError);
	}

	if (!SceneLighting::CollectPointLights(scene, transforms, active,
	                                       lights, lightError, &invalidLight)) {
		add(invalidLight, lightError);
	}

	std::vector<SpotLightData> spotLights;

	if (!SceneLighting::CollectSpotLights(scene, transforms, active,
	                                      spotLights, lightError, &invalidLight)) {
		add(invalidLight, lightError);
	}
}

const AnimationClipComponent *InspectAnimationClip(
    const Scene &scene, SceneObjectId id, const SceneObject &object,
    AnimationClipComponent &resolvedClip, const auto &add) {
	if (!object.animationClip)
		return nullptr;

	const auto *clip = &*object.animationClip;
	if (clip->usesAsset) {
		std::string issue;
		if (!AnimationClipAsset::Resolve(*clip, resolvedClip, issue)) {
			add(id, issue);
			return nullptr;
		}
		clip = &resolvedClip;
	}

	if (!clip->IsValid()) {
		add(id, "Animation Clip settings are invalid.");
		return clip;
	}

	if (const auto issue = SceneValidation::InspectAnimationTargets(*clip, scene.GetObjects());
	    !issue.empty())
		add(id, issue);
	return clip;
}

std::string_view InspectAnimationActionTarget(const TriggerAction &action,
                                              const SceneObject &target) {
	if (action.IsAnimationClipOperation() &&
	    !target.animationClip) {
		return "Animation Clip controls require a target with Animation Clip.";
	}

	if (action.IsMotionPathOperation() && !target.motionPath) {
		return "Motion Path Trigger Actions require a target "
		        "with a Motion Path.";
	}

	if (action.IsTransformAnimationOperation() &&
	    !target.transformAnimation) {
		return "Transform Animation Trigger Actions require a "
		        "target with Transform Animation.";
	}
	return {};
}

bool HasEnabledScriptAsset(const SceneObject &target) {
	return target.script && target.script->enabled && !target.script->asset.empty();
}

std::string_view InspectEffectActionTarget(const TriggerAction &action,
                                           const SceneObject &target) {
	if (action.operation ==
	        TriggerAction::Operation::EMIT_PARTICLES &&
	    !target.particleEmitter) {
		return "Emit Particles requires a target with a "
		        "Particle Emitter.";
	}

	if (action.operation ==
	        TriggerAction::Operation::LAUNCH_CHARACTER &&
	    !target.character) {
		return "Launch Character requires a target with a "
		        "Character Controller.";
	}
	if (action.operation ==
	        TriggerAction::Operation::RESPAWN_CHARACTER &&
	    (!target.character || !target.respawn)) {
		return "Respawn Character requires a target with "
		        "Character Controller and Respawn.";
	}
	if (action.IsAnimatorOperation() && !target.animator) {
		return "Animator Trigger Actions require a target "
		        "with an Animator.";
	}

	if (action.operation ==
	        TriggerAction::Operation::SEND_SCRIPT_MESSAGE &&
	    (action.messageName.empty() || !HasEnabledScriptAsset(target))) {
		return "Send Script Message requires a name and a "
		        "target with an enabled Lua Script.";
	}

	if (action.IsAudioOperation() && !target.audioSource) {
		return "Audio Trigger Actions require an Audio Source "
		        "on their target.";
	}
	return {};
}

std::string_view InspectActionTarget(const Scene &scene, const TriggerAction &action) {
	if (!action.UsesTarget())
		return {};
	const auto *target = scene.FindObject(action.target);
	if (!target) {
		return "Trigger Actions require an existing target "
		        "for each action.";
	}

	if (action.UsesDestination() &&
	    !scene.Contains(action.destination)) {
		return "Teleport and Set Checkpoint require an existing "
		    "destination.";
	}

	if (action.operation ==
	        TriggerAction::Operation::SET_CHECKPOINT &&
	    (!target->character || !target->respawn)) {
		return "Set Checkpoint requires a target with "
		        "Character Controller and Respawn.";
	}

	if (action.operation ==
	        TriggerAction::Operation::SET_CAMERA &&
	    !target->camera) {
		return "Set Camera requires a target with a Camera "
		        "component.";
	}

	if (const auto issue = InspectAnimationActionTarget(action, *target); !issue.empty())
		return issue;
	return InspectEffectActionTarget(action, *target);
}

void InspectTriggerSource(SceneObjectId id, const SceneObject &object, const auto &add) {
	bool requiresTrigger = false, requiresButton = false;

	for (const auto &action : object.triggerActions->actions) {
		requiresButton |= action.UsesButton();
		requiresTrigger |= action.UsesContact();
	}

	if (requiresTrigger &&
	    (!object.collider || !object.collider->isTrigger))
		add(id, "Contact Trigger Actions require a Collider with "
		        "Is Trigger enabled.");
	if (requiresButton && !object.button)
		add(id,
		    "Button Trigger Actions require a UI Button.");
}

void InspectTriggerActions(const Scene &scene, SceneObjectId id,
                           const SceneObject &object,
                           const AnimationClipComponent *clip, const auto &add) {
	if (!object.triggerActions)
		return;
	if (!object.triggerActions->IsValid()) {
		add(id, "Trigger Actions settings are invalid.");
		return;
	}

	InspectTriggerSource(id, object, add);
	const auto &actions = object.triggerActions->actions;
	for (std::size_t index = 0; index < actions.size(); ++index) {
		const auto &action = actions[index];
		const bool marker = action.event == TriggerAction::Event::ANIMATION_CLIP_MARKER;
		if (TriggerAction::IsAnimationClipEvent(action.event) && !clip) {
			add(id, std::format("Trigger Action {} requires an Animation Clip.", index + 1));
			continue;
		}
		if (marker && action.clipTime > clip->duration) {
			add(id, std::format("Trigger Action {} sets its Animation Clip marker at {} s, "
			                    "past the clip duration of {} s.",
			                    index + 1, action.clipTime, clip->duration),
			    object.animationClip->usesAsset ? object.animationClip->asset
			                                    : std::filesystem::path{});
			continue;
		}

		if (action.event == TriggerAction::Event::INPUT_PRESSED &&
		    action.inputAction.empty()) {
			add(id, "Input Pressed requires a named input action.");
			break;
		}

		if (action.operation ==
		    TriggerAction::Operation::LOAD_SCENE) {
			if (action.scenePath.empty())
				add(id, "Load Scene requires a destination scene "
				        "asset.");
			continue;
		}

		if (const auto issue = InspectActionTarget(scene, action); !issue.empty()) {
			add(id, issue);
			break;
		}
	}
}
void InspectScriptSettings(const Scene &scene, SceneObjectId id,
                           const SceneObject &object, const auto &add) {
	if (object.script && object.script->enabled) {
		if (!object.script->IsValid())
			add(id, "Lua Script settings are invalid.");
		else if (!object.script->asset.empty())
			for (const auto &[name, target] : object.script->references) {
				(void)name;

				if (target && !scene.Contains(target)) {
					add(id, "A Script object reference points to a missing "
					        "object.");
					break;
				}
			}
	}
}

void InspectRenderableAndScript(const Scene &scene, SceneObjectId id,
                                const SceneObject &object, const auto &add) {
	if ((object.mesh && !object.mesh->IsValid()) ||
	    (object.meshRenderer && !object.meshRenderer->IsValid())) {
		add(id, "Mesh or Mesh Renderer settings are invalid.");
	}

	if (object.audioSource && !object.audioSource->IsValid()) {
		add(id, "Audio Source settings or WAV reference are invalid.");
	}

	InspectScriptSettings(scene, id, object, add);

	if (object.animator &&
	    (!object.animator->IsValid() || !object.HasMesh()))
		add(id,
		    "Animator requires valid settings and a Mesh with a model.");
	if (object.particleEmitter && !object.particleEmitter->IsValid())
		add(id, "Particle Emitter settings are invalid.");
}

void InspectMotionSettings(SceneObjectId id, const SceneObject &object, const auto &add) {
	if (object.transformAnimation &&
	    (!object.transformAnimation->IsValid() || object.motionPath ||
	     object.character || object.followCamera))
		add(id, "Transform Animation requires valid keys and cannot share "
		        "an object with Motion Path, Character Controller or "
		        "Follow Camera.");
	if (object.motionPath && (!object.motionPath->IsValid() ||
	                          object.character || object.followCamera)) {
		add(id, "Motion Path requires valid points and cannot share an "
		        "object with Character Controller or Follow Camera.");
	}

	if (object.colorTint && !object.colorTint->IsValid()) {
		add(id, "Color Tint settings are invalid.");
	}
}

void InspectCharacterSettings(SceneObjectId id, const SceneObject &object, const auto &add) {
	if (object.character) {
		if (!object.collider || object.collider->isTrigger ||
		    !object.character->IsValid()) {
			add(id, "Character Controller requires a non-trigger "
			        "Collider and "
			        "valid movement settings.");
		}
	}
}

void InspectCameraSettings(SceneObjectId id, const SceneObject &object,
                           SceneObjectId &primary, const auto &add) {
	if (object.camera) {
		if (!object.camera->IsValid() ||
		    !TransformUtils::IsValid(object.transform)) {
			add(id, "Camera settings or transform are invalid.");
		}

		if (object.camera->primary) {
			if (primary) {
				add(id, std::format("Only one Camera can be marked "
				                    "Primary. Conflicts with object ID {}.",
				                    primary));
			} else {
				primary = id;
			}
		}
	}
}

void InspectPlacementSettings(const Scene &scene, SceneObjectId id, const SceneObject &object,
                              const SceneHierarchy::WorldTransforms &transforms,
                              bool resolvedInitial, const auto &add) {
	if (object.respawn &&
	    (!object.character || !object.respawn->IsValid())) {
		add(id,
		    "Respawn requires a Character Controller and valid settings.");
	}

	AxisAlignedBox body;

	if (object.collider &&
	    !ColliderUtils::GetWorldBounds(*object.collider,
	                                   transforms.at(id).matrix, body)) {
		add(id, "Collider cannot be represented at its transform.");
	}

	if (object.followCamera) {
		Transform cameraTransform;

		// 不正な依存関係は、個別検証で各物体へ報告する。
		const bool valid =
		    resolvedInitial || SceneCameraUtils::GetInitialTransform(
		                           scene, id, cameraTransform);

		if (!valid) {
			add(id, "Follow Camera requires valid Camera settings, a valid "
			        "target and pose, and no circular or broken chain or "
			        "Character Controller on the same object.");
		}
	}
}

void InspectActiveObjects(const Scene &scene, const SceneActivity::States &active,
                          const SceneHierarchy::WorldTransforms &transforms,
                          bool resolvedInitial, SceneObjectId &primary, const auto &add) {
	for (const auto &[id, object] : scene.GetObjects()) {
		if (!active.at(id)) {
			continue;
		}

		InspectRenderableAndScript(scene, id, object, add);

		InspectMotionSettings(id, object, add);

		AnimationClipComponent resolvedClip;
		const auto *clip =
		    InspectAnimationClip(scene, id, object, resolvedClip, add);
		InspectTriggerActions(scene, id, object, clip, add);

		InspectCharacterSettings(id, object, add);

		InspectCameraSettings(id, object, primary, add);

		InspectPlacementSettings(scene, id, object, transforms, resolvedInitial, add);
	}
}

void InspectRespawnPlacement(
    SceneObjectId id, const SceneObject &object, const SceneWorldTransform &transform,
    bool resolveInitialPose, const CollisionWorld &world,
    CharacterController &controller, const auto &add) {
	if (object.respawn && object.respawn->IsValid() &&
	    (resolveInitialPose || !object.respawn->useStartPosition)) {
		const auto &settings = *object.respawn;
		auto recovery = transform.matrix;

		if (!settings.useStartPosition) {
			recovery._41 = settings.position.x;
			recovery._42 = settings.position.y;
			recovery._43 = settings.position.z;
		}

		if ((resolveInitialPose &&
		     !settings.IsSafe(transform.GetPosition())) ||
		    !settings.IsSafe({recovery._41, recovery._42, recovery._43}) ||
		    !controller.Initialize(recovery, *object.collider,
		                           *object.character, world)) {
			add(id, "The character and its respawn point must be on the safe side of "
			        "the respawn boundary and outside solid colliders.");
		}
	}
}

void InspectCharacterPlacement(
    const Scene &scene, const Scene &initial, const SceneActivity::States &active,
    const SceneHierarchy::WorldTransforms &transforms, const CollisionWorld *previousWorld,
    bool resolveInitialPose, const auto &add) {
	for (const auto &[id, object] : scene.GetObjects()) {
		if (!active.at(id) || !object.character ||
		    !object.character->IsValid() || !object.collider) {
			continue;
		}

		auto world = previousWorld ? *previousWorld : CollisionWorld{};

		std::vector<SceneObjectId> ignored;

		if (!SceneHierarchy::GetSubtree(initial, id, ignored) ||
		    !world.Rebuild(initial, transforms, active, ignored)) {
			// 不正な障害物は上の一覧で報告し、修正後にキャラクターの配置を再検証する。
			continue;
		}

		CharacterController controller;

		if (!controller.Initialize(transforms.at(id).matrix, *object.collider,
		                           *object.character, world)) {
			add(id, "The character starts inside a collider or has an invalid "
			        "transform or Collider.");
		}

		InspectRespawnPlacement(id, object, transforms.at(id), resolveInitialPose,
		                       world, controller, add);
	}
}

void InspectInitialCamera(const Scene &scene, SceneObjectId primary, const CameraPose &fallbackPose,
                          const SceneHierarchy::WorldTransforms &transforms,
                          bool resolveInitialPose, const auto &add) {
	if (primary) {
		const auto &object = *scene.FindObject(primary);
		CameraPose pose;

		bool hasPose = true;

		if (resolveInitialPose) {
			hasPose = SceneCameraUtils::GetInitialPose(scene, primary, pose);
		} else {
			pose = SceneCameraUtils::FromWorldTransform(transforms.at(primary));
		}

		if (!hasPose || !Camera::IsValidPose(pose) ||
		    !object.camera->settings.IsValid()) {
			add(primary, "Camera pose or projection is invalid.");
		}
	} else if (!Camera::IsValidPose(fallbackPose) ||
	           !CameraSettings{}.IsValid()) {
		add(0, "Fallback Camera pose or projection is invalid.");
	}
}

void InspectInitialAudio(const Scene &initial, SceneObjectId primary, const CameraPose &fallbackPose,
                         const SceneHierarchy::WorldTransforms &transforms,
                         const SceneActivity::States &active, const auto &add) {
	CameraPose listenerCamera = fallbackPose;
	if (primary)
		listenerCamera =
		    SceneCameraUtils::FromWorldTransform(transforms.at(primary));
	SceneAudioFrame audioFrame;
	std::string audioError;
	SceneObjectId invalidAudio = 0;
	if (!SceneAudio::Collect(initial, listenerCamera, transforms, active,
	                         audioFrame, audioError, &invalidAudio))
		add(invalidAudio, audioError);
}
} // namespace

std::string_view SceneValidation::InspectAnimationTarget(
    const SceneObject *object, const AnimationClipTrack &track) {
	if (object && object->CanAnimate(track))
		return {};
	return "Animation Clip target is missing a required component "
	       "or has another transform controller.";
}

std::string_view SceneValidation::InspectAnimationTargets(
    const AnimationClipComponent &clip,
    const std::map<SceneObjectId, SceneObject> &objects) {
	for (const auto &track : clip.tracks) {
		const auto target = objects.find(track.target);
		const auto *object = target == objects.end() ? nullptr : &target->second;
		if (const auto issue = InspectAnimationTarget(object, track); !issue.empty())
			return issue;
	}
	return {};
}

std::vector<SceneValidationIssue>
SceneValidation::Inspect(const Scene &scene, const CameraPose &fallbackPose,
                         bool resolveInitialPose,
                         const CollisionWorld *previousWorld) {
	std::vector<SceneValidationIssue> issues;
	const auto add = [&](SceneObjectId id, std::string_view reason,
	                     const std::filesystem::path &asset = {}) {
		const auto *object = scene.FindObject(id);
		issues.push_back(
		    {id, object
		             ? std::format(
		                   "{} Object: \"{}\" (ID {}).", reason,
		                   object->name.empty() ? "Object" : object->name, id)
		             : std::string(reason),
		     asset});
	};
	SceneObjectId primary = 0;
	SceneActivity::States active;
	SceneHierarchy::WorldTransforms sourceTransforms;
	SceneHierarchy::EvaluationError hierarchyError;

	if (!SceneActivity::BuildStatesAndWorldTransforms(scene, active, sourceTransforms,
	                                                  &hierarchyError)) {
		issues.push_back({hierarchyError.objectId, std::move(hierarchyError.message), {}});
		return issues;
	}

	InspectLighting(scene, sourceTransforms, active, add);

	std::string physicsError;
	SceneObjectId invalidPhysics = 0;
	if (!ScenePhysics::Validate(scene, active, sourceTransforms, physicsError,
	                            &invalidPhysics))
		add(invalidPhysics, physicsError);
	std::vector<UIElement> uiElements;
	std::string uiError;
	SceneObjectId invalidUI = 0;
	if (!CanvasLayout::Collect(scene, 1280, 720, uiElements, uiError,
	                           &invalidUI))
		add(invalidUI, uiError);
	Scene resolved;
	std::string followError;
	std::vector<SceneObjectId> order;
	const bool resolvedInitial =
	    resolveInitialPose
	        ? SceneCameraUtils::ResolveInitialScene(scene, resolved,
	                                                followError)
	        : SceneCameraUtils::GetUpdateOrder(scene, order, followError);
	const bool useResolved = resolvedInitial && resolveInitialPose;
	const auto &initial = useResolved ? resolved : scene;
	SceneHierarchy::WorldTransforms resolvedTransforms;
	if (useResolved &&
	    !SceneHierarchy::BuildWorldTransforms(resolved, resolvedTransforms, nullptr, &hierarchyError)) {
		issues.push_back({hierarchyError.objectId, std::move(hierarchyError.message), {}});
		return issues;
	}
	const auto &transforms = useResolved ? resolvedTransforms : sourceTransforms;

	InspectActiveObjects(scene, active, transforms, resolvedInitial, primary, add);

	InspectCharacterPlacement(scene, initial, active, transforms, previousWorld, resolveInitialPose, add);

	InspectInitialCamera(scene, primary, fallbackPose, transforms, resolveInitialPose, add);

	if (issues.empty())
		InspectInitialAudio(initial, primary, fallbackPose, transforms, active, add);

	return issues;
}

std::vector<SceneValidationIssue>
SceneValidation::InspectInputs(const Scene &scene,
                               std::span<const GameActionBinding> bindings) {
	return InspectInputs(scene.GetObjects(), bindings);
}

namespace {
// 問題を見つけるたびに通知する。通知先がfalseを返すと、それ以降は検査しない。
bool VisitInputIssues(const std::map<SceneObjectId, SceneObject> &objects,
                      std::span<const GameActionBinding> bindings, auto onIssue) {
	for (const auto &[id, object] : objects) {
		if (!object.triggerActions)
			continue;
		const auto &actions = object.triggerActions->actions;

		for (std::size_t i = 0; i < actions.size(); ++i) {
			const auto &name = actions[i].inputAction;
			if (name.empty())
				continue;
			const auto binding =
			    std::ranges::find(bindings, name, &GameActionBinding::name);
			const bool isDefined = binding != bindings.end();
			if (isDefined && binding->HasAssignedInput())
				continue;
			const auto *reason = isDefined ? "has no input binding"
			                               : "does not exist in Game Settings";
			SceneValidationIssue issue{
			    .objectId = id,
			    .message = std::format("Named input '{}' {}. Object {} (ID {}), Trigger Action {}.",
			                           name, reason, object.name.empty() ? "Object" : object.name,
			                           id, i + 1),
			};
			if (!onIssue(std::move(issue)))
				return false;
		}
	}
	return true;
}
}

std::vector<SceneValidationIssue>
SceneValidation::InspectInputs(const std::map<SceneObjectId, SceneObject> &objects,
                               std::span<const GameActionBinding> bindings) {
	std::vector<SceneValidationIssue> issues;
	VisitInputIssues(objects, bindings, [&](SceneValidationIssue issue) {
		issues.push_back(std::move(issue));
		return true;
	});
	return issues;
}

bool SceneValidation::ValidateInputs(
    const Scene &scene, std::span<const GameActionBinding> bindings,
    std::string &error, SceneObjectId *invalidObject) {
	error.clear();
	if (invalidObject)
		*invalidObject = 0;

	const auto reportFirstIssue = [&](SceneValidationIssue issue) {
		error = std::move(issue.message);
		if (invalidObject)
			*invalidObject = issue.objectId;
		return false;
	};
	return VisitInputIssues(scene.GetObjects(), bindings, reportFirstIssue);
}
