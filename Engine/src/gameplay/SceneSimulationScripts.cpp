#include "gameplay/SceneCameraUtils.h"
#include "gameplay/SceneSimulation.h"
#include "graphics/camera/Camera.h"
#include "math/TransformUtils.h"
#include "scene/SceneHierarchy.h"
#include "scene/SceneSerializer.h"
#include <algorithm>
#include <set>
#include <utility>

namespace {
bool UsesSimulationTransform(const SceneObject &object) {
	return object.collider || object.rigidBody || object.character ||
	       object.camera || object.motionPath || object.transformAnimation ||
	       object.animator || object.particleEmitter || object.audioSource ||
	       object.audioListener || object.directionalLight || object.pointLight ||
	       object.spotLight;
}

std::set<SceneObjectId> CollectSimulationTransformIds(const Scene &scene) {
	std::set<SceneObjectId> required;
	// 実行状態がワールド姿勢を参照する物体と、その祖先を記録する。
	const auto includeAncestors = [&](SceneObjectId id) {
		while (id && required.insert(id).second) {
			const auto *object = scene.FindObject(id);
			id = object ? object->GetParentId() : 0;
		}
	};
	for (const auto &[id, object] : scene.GetObjects()) {
		if (UsesSimulationTransform(object)) {
			includeAncestors(id);
		}
		if (object.followCamera)
			includeAncestors(object.followCamera->target);
	}
	return required;
}

bool IsStandaloneCamera(const Scene &scene, SceneObjectId id,
                        const SceneObject &camera) {
	if (!camera.camera || camera.GetParentId() || camera.collider ||
	    camera.rigidBody || camera.character || camera.followCamera ||
	    camera.motionPath || camera.transformAnimation) {
		return false;
	}

	return std::ranges::none_of(scene.GetObjects(), [id](const auto &entry) {
		const auto &object = entry.second;
		return object.GetParentId() == id ||
		       (object.followCamera && object.followCamera->target == id);
	});
}

bool MatchesSimulationExceptTransformAndVolume(const SceneObject &before,
                                               const SceneObject &after) {
	auto compared = after;
	compared.transform = before.transform;
	if (compared.audioSource && before.audioSource)
		compared.audioSource->volume = before.audioSource->volume;
	return before.HasSameSimulationSettings(compared);
}

std::vector<SceneObjectId> CollectChangedTransforms(const Scene &original,
                                                    const Scene &candidate) {
	std::vector<SceneObjectId> transformed;

	for (const auto &[id, object] : candidate.GetObjects()) {
		const auto *before = original.FindObject(id);
		if (!before)
			continue;
		if (!TransformUtils::AreEqual(before->transform, object.transform))
			transformed.push_back(id);
	}
	return transformed;
}
} // namespace

bool SceneSimulation::ApplyScripts(float seconds, const CharacterInput &input,
                                   ScriptPhase phase, std::string &error,
                                   SceneObjectId *invalidObject,
                                   std::span<const GameActionState> actions,
                                   const UIInput *viewport) {
	if (!scripts_.HasInstances())
		return true;
	const bool startOnly = phase == ScriptPhase::START;
	Scene candidate;
	candidate.CopyFrom(scene_);
	auto scripts = scripts_;
	auto physics = physics_;
	auto animations = animations_;
	auto particles = particles_;
	auto animators = animators_;
	auto audio = audioActions_;
	std::filesystem::path requestedScene;
	auto game = sharedScriptData_;
	std::map<SceneObjectId, bool> clipPauses;
	// すべてのupdateに、物理・Trigger処理後でLua変更前の同じキャラクター状態を渡す。
	const auto character = startOnly ? std::nullopt : GetCharacterState();
	const CameraTransitionView transitionView{camera_, pose_};
	if (!scripts.Run(
	        candidate, seconds, input, frameEvents_, startOnly, error,
	        invalidObject,
	        startOnly ? std::span<const SceneObjectId>{} : ui_.GetClicks(),
	        &physics,
	        startOnly ? std::span<const CollisionEvent>{}
	                  : collisions_.GetEvents(),
	        &audio, &requestedScene, &game, actions, &animations, &particles,
	        &animators, viewport, character ? &*character : nullptr,
	        cameraTransition_ ? &transitionView : nullptr, &clipPauses))
		return false;

	const bool valid = startOnly
	                       ? SceneSerializer::Validate(candidate)
	                       : SceneSerializer::ValidateChanges(candidate, scene_);
	if (!valid) {
		error = "Script changes contain invalid scene data.";
		return false;
	}
	const auto applyScriptResults = [&](SceneSimulation &target) {
		target.scripts_ = std::move(scripts);
		target.physics_ = std::move(physics);
		target.animations_ = std::move(animations);
		target.particles_ = std::move(particles);
		target.animators_ = std::move(animators);
		target.audioActions_ = std::move(audio);
		if (!requestedScene.empty())
			target.pendingScene_ = SceneLoadRequest{std::move(requestedScene), {}};
		target.sharedScriptData_ = std::move(game);
	};

	std::optional<CameraPose> updatedPose;
	if (CanApplyScriptChangesWithoutSync(candidate, startOnly, updatedPose)) {
		if (updatedPose)
			pose_ = *updatedPose;
		scene_.AdoptValidated(candidate);
		applyScriptResults(*this);
		ApplyClipPauses(clipPauses);
		return true;
	}

	const auto transformed = CollectChangedTransforms(scene_, candidate);

	SceneSimulation next;
	next.CopyFrom(*this);
	applyScriptResults(next);
	std::vector<TriggerEvent> generated;
	if (!next.SynchronizeSceneChanges(candidate, transformed, error,
	                                  invalidObject, &generated))
		return false;
	if (!startOnly)
		next.scripts_.QueueTriggers(generated);
	next.ApplyClipPauses(clipPauses);
	AdoptCandidate(next);
	return true;
}

bool SceneSimulation::CanApplyScriptChangesWithoutSync(
    const Scene &candidate, bool startOnly, std::optional<CameraPose> &updatedPose) const {
	const auto &beforeObjects = scene_.GetObjects();
	const auto &afterObjects = candidate.GetObjects();
	std::optional<std::set<SceneObjectId>> simulationTransforms;
	const auto needsTransformSync = [&](SceneObjectId id) {
		if (!simulationTransforms)
			simulationTransforms = CollectSimulationTransformIds(candidate);
		return simulationTransforms->contains(id);
	};
	// 描画と音量だけが変わるフレームは、物理やTriggerの状態を保つ。
	return std::ranges::equal(
	    beforeObjects, afterObjects, [&](const auto &before, const auto &after) {
		    if (before.first != after.first)
			    return false;
		    const auto &oldObject = before.second;
		    const auto &newObject = after.second;
		    if (oldObject.HasSameSimulationSettings(newObject))
			    return true;
		    if (startOnly)
			    return false;

		    const bool moved = !TransformUtils::AreEqual(oldObject.transform,
		                                                newObject.transform);
		    const bool standaloneCamera =
		        moved && after.first == camera_ && !cameraTransition_ &&
		        IsStandaloneCamera(candidate, camera_, newObject);
		    if (moved && !standaloneCamera && needsTransformSync(after.first))
			    return false;

		    // 同期不要と判定した姿勢と音量を除いて、残りの設定を比較する。
		    if (!MatchesSimulationExceptTransformAndVolume(oldObject, newObject))
			    return false;
		    if (standaloneCamera) {
			    CameraPose pose;
			    if (!SceneCameraUtils::GetWorldPose(candidate, camera_, pose) ||
			        !Camera::IsValidPose(pose))
				    return false;
			    updatedPose = pose;
		    }
		    return true;
	    });
}
