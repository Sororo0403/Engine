#include "gameplay/SceneCameraUtils.h"
#include "gameplay/SceneSimulation.h"

#include "math/TransformUtils.h"
#include "scene/SceneActivity.h"
#include "scene/SceneHierarchy.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <iterator>
#include <utility>

namespace {
const TriggerActionsComponent *FindContactActions(const Scene &scene, SceneObjectId id) {
	const auto *object = scene.FindObject(id);
	if (!object || !object->collider || !object->collider->isTrigger ||
	    !object->triggerActions || object->triggerActions->actions.empty())
		return nullptr;
	return &*object->triggerActions;
}

bool CanReceiveContactSignal(const Scene &scene, SceneObjectId id) {
	return FindContactActions(scene, id) && SceneActivity::IsActive(scene, id);
}

bool MatchesContactCharacter(const TriggerAction &action, SceneObjectId other) {
	return !action.UsesContact() || !action.TargetsContactCharacter() ||
	       other == action.target;
}

std::optional<bool> WorldTransformChanged(const Scene &beforeScene, const Scene &afterScene,
                                          SceneObjectId id) {
	SceneWorldTransform before, after;
	if (!SceneHierarchy::GetWorldTransform(beforeScene, id, before) ||
	    !SceneHierarchy::GetWorldTransform(afterScene, id, after)) {
		return std::nullopt;
	}
	return std::memcmp(&before.matrix, &after.matrix, sizeof(before.matrix)) != 0;
}

bool ResolveActionDestinations(
    const Scene &scene, const std::map<SceneObjectId, SceneObjectId> &destinations,
    std::map<SceneObjectId, DirectX::XMFLOAT3> &positions,
    const char *diagnostic, std::string &error, SceneObjectId *invalidObject) {
	for (const auto &[target, destination] : destinations) {
		DirectX::XMFLOAT3 position;
		if (!SceneHierarchy::GetWorldPosition(scene, destination, position)) {
			error = diagnostic;
			if (invalidObject) {
				*invalidObject = destination;
			}
			return false;
		}
		positions.emplace(target, position);
	}
	return true;
}

bool CanReceiveActionEvent(const SceneObject &object, TriggerAction::Event event) {
	using Event = TriggerAction::Event;
	if (TriggerAction::IsAnimationClipEvent(event)) {
		return object.animationClip.has_value();
	}
	switch (event) {
	case Event::BUTTON_CLICK:
	case Event::BUTTON_FOCUS:
		return object.button && object.button->enabled;
	case Event::INPUT_PRESSED:
		return true;
	default:
		return object.collider && object.collider->isTrigger;
	}
}

/// <summary>
/// 進入・退出・操作入力を発生させた相手が、操作の接触条件を満たすか確認する
/// </summary>
bool MatchesContact(const TriggerAction &action, const SceneObject *other) {
	if (!action.contactTag.empty() &&
	    (!other || other->tag != action.contactTag))
		return false;
	switch (action.contact) {
	case TriggerAction::Contact::ANY:
		return true;
	case TriggerAction::Contact::CHARACTER:
		return other && other->character.has_value();
	case TriggerAction::Contact::DYNAMIC_BODY:
		return other && other->rigidBody && other->rigidBody->enabled &&
		       !other->rigidBody->isKinematic;
	}

	return false;
}
} // namespace

void SceneSimulation::CopyFrom(const SceneSimulation &source) {
	scene_.CopyFrom(source.scene_);
	TransferState(source);
}

void SceneSimulation::AdoptCandidate(SceneSimulation &source) {
	// 検証済みの候補を、発行済みIDを保持したまま反映する。
	scene_.AdoptValidated(source.scene_);
	TransferState(std::move(source));
	failedDestination_.reset();
}

template <class Source>
void SceneSimulation::TransferState(Source &&source) {
	// コピーと反映で同じ状態を引き継ぐ。シーン本体と遷移失敗情報は呼び出し側で扱う。
	sharedScriptData_ = std::forward<Source>(source).sharedScriptData_;
	world_ = std::forward<Source>(source).world_;
	triggers_ = std::forward<Source>(source).triggers_;
	collisions_ = std::forward<Source>(source).collisions_;
	controllers_ = std::forward<Source>(source).controllers_;
	motion_ = std::forward<Source>(source).motion_;
	animations_ = std::forward<Source>(source).animations_;
	particles_ = std::forward<Source>(source).particles_;
	animators_ = std::forward<Source>(source).animators_;
	resourceLoaders_ = std::forward<Source>(source).resourceLoaders_;
	rigidBodyGravity_ = std::forward<Source>(source).rigidBodyGravity_;
	physics_ = std::forward<Source>(source).physics_;
	scripts_ = std::forward<Source>(source).scripts_;
	ui_ = std::forward<Source>(source).ui_;
	character_ = std::forward<Source>(source).character_;
	camera_ = std::forward<Source>(source).camera_;
	updateOrder_ = std::forward<Source>(source).updateOrder_;
	followPoses_ = std::forward<Source>(source).followPoses_;
	orbitStates_ = std::forward<Source>(source).orbitStates_;
	spawns_ = std::forward<Source>(source).spawns_;
	respawnCount_ = std::forward<Source>(source).respawnCount_;
	pose_ = std::forward<Source>(source).pose_;
	cameraTransition_ = std::forward<Source>(source).cameraTransition_;
	fallbackPose_ = std::forward<Source>(source).fallbackPose_;
	cameraSettings_ = std::forward<Source>(source).cameraSettings_;
	playing_ = std::forward<Source>(source).playing_;
	frameEvents_ = std::forward<Source>(source).frameEvents_;
	audioActions_ = std::forward<Source>(source).audioActions_;
	audioRevision_ = std::forward<Source>(source).audioRevision_;
	animationClips_ = std::forward<Source>(source).animationClips_;
	pendingActionSignals_ = std::forward<Source>(source).pendingActionSignals_;
	delayedActions_ = std::forward<Source>(source).delayedActions_;
	firedActions_ = std::forward<Source>(source).firedActions_;
	occupiedActions_ = std::forward<Source>(source).occupiedActions_;
	lastUpdateError_ = std::forward<Source>(source).lastUpdateError_;
	pendingScene_ = std::forward<Source>(source).pendingScene_;
	gamePaused_ = std::forward<Source>(source).gamePaused_;
	origin_ = std::forward<Source>(source).origin_;
	quitRequested_ = std::forward<Source>(source).quitRequested_;
	sceneRevision_ = std::forward<Source>(source).sceneRevision_;
}

void SceneSimulation::QueueActionSignals(
    std::span<const TriggerEvent> events,
    std::vector<ActionSignal> &signals) const {
	for (const auto &event : events) {
		if (!event.IsContactChange()) {
			continue;
		}

		const auto actionEvent = event.type == TriggerEvent::Type::ENTER
		                             ? TriggerAction::Event::ENTER
		                             : TriggerAction::Event::EXIT;
		for (const auto id : std::array{event.contact.first, event.contact.second}) {
			if (CanReceiveContactSignal(scene_, id))
				signals.push_back({id, actionEvent, event.contact.Other(id)});
		}
	}
}

void SceneSimulation::CollectOccupiedActions(
    std::set<std::pair<SceneObjectId, std::size_t>> &occupied) const {
	for (const auto &contact : triggers_.GetContacts()) {
		for (const auto id : std::array{contact.first, contact.second}) {
			const auto *trigger = FindContactActions(scene_, id);
			if (!trigger)
				continue;
			const auto other = contact.Other(id);
			const auto *otherObject = scene_.FindObject(other);
			const auto &actions = trigger->actions;

			for (std::size_t i = 0; i < actions.size(); ++i) {
				const auto &action = actions[i];
				if (!action.UsesOccupancy() ||
				    !MatchesContactCharacter(action, other) ||
				    !MatchesContact(action, otherObject))
					continue;
				occupied.emplace(id, i);
			}
		}
	}
}

void SceneSimulation::QueueOccupancySignals(
    std::vector<ActionSignal> &signals,
    std::set<std::pair<SceneObjectId, std::size_t>> &occupied) const {
	CollectOccupiedActions(occupied);

	auto previous = occupiedActions_.begin();
	auto current = occupied.cbegin();
	const auto previousEnd = occupiedActions_.end();
	const auto currentEnd = occupied.cend();
	// 変更のあった組だけを、物体IDとアクションの添字の順に通知する。
	while (previous != previousEnd || current != currentEnd) {
		if (previous != previousEnd && current != currentEnd && *previous == *current) {
			++previous;
			++current;
			continue;
		}
		const bool entered = previous == previousEnd ||
		                     (current != currentEnd && *current < *previous);
		const auto [id, index] = entered ? *current++ : *previous++;
		const auto *object = scene_.FindObject(id);
		if (!object || !object->triggerActions ||
		    index >= object->triggerActions->actions.size() ||
		    !SceneActivity::IsActive(scene_, id))
			continue;
		const auto &action = object->triggerActions->actions[index];
		const auto event = entered
		                       ? TriggerAction::Event::FIRST_ENTER
		                       : TriggerAction::Event::LAST_EXIT;
		if (action.event == event)
			signals.push_back({id, event, action.target, index});
	}
}

void SceneSimulation::CollectQueuedActionSignals(float seconds,
                                                 std::vector<ActionSignal> &signals) {
	const auto isDue = [](const DelayedTriggerAction &pending) {
		return pending.remaining <= 0;
	};
	// 新しく予約する操作には、条件を満たすまでに使った今回の時間を引かない。
	for (auto &pending : delayedActions_) {
		pending.remaining -= seconds;
		if (isDue(pending))
			signals.push_back(pending.signal);
	}
	std::erase_if(delayedActions_, isDue);

	signals.insert(signals.end(), pendingActionSignals_.begin(),
	               pendingActionSignals_.end());
	pendingActionSignals_.clear();
}

void SceneSimulation::QueueInteractionSignals(std::vector<ActionSignal> &signals) const {
	if (gamePaused_ || character_ == 0) {
		return;
	}

	// 通過経路ではなく現在の接触を使い、床や他の物体の重なりからは操作しない。
	for (const auto &contact : triggers_.GetContacts()) {
		const auto receiver = contact.Other(character_);
		if (CanReceiveContactSignal(scene_, receiver)) {
			signals.push_back(
			    {receiver, TriggerAction::Event::INTERACT, character_});
		}
	}
}

void SceneSimulation::QueueNamedInputSignals(
    std::span<const std::string_view> pressedActions, std::vector<ActionSignal> &signals) const {
	if (pressedActions.empty()) {
		return;
	}

	for (const auto &[id, object] : scene_.GetObjects()) {
		if (!object.triggerActions || !SceneActivity::IsActive(scene_, id))
			continue;
		const auto &actions = object.triggerActions->actions;

		for (std::size_t i = 0; i < actions.size(); ++i) {
			if (actions[i].event == TriggerAction::Event::INPUT_PRESSED &&
			    std::ranges::find(pressedActions, actions[i].inputAction) != pressedActions.end())
				signals.push_back(
				    {id, TriggerAction::Event::INPUT_PRESSED, 0, i});
		}
	}
}

struct SceneSimulation::TriggerActionBatch {
	decltype(firedActions_) fired;
	std::map<SceneObjectId, bool> requested;
	std::map<SceneObjectId, SceneMotion::Playback> motionPlayback;
	std::map<SceneObjectId, TriggerAction::Operation> animationPlayback;
	std::map<SceneObjectId, TriggerAction::Operation> animatorPlayback;
	std::map<SceneObjectId, bool> animationClips;
	std::map<SceneObjectId, bool> clipPaused;
	std::vector<SceneObjectId> particleBursts;
	std::vector<ScriptMessage> scriptMessages;
	decltype(audioActions_) audio;
	std::map<SceneObjectId, SceneObjectId> destinations;
	// 同じ更新で同じキャラクターに複数の設定が届いた場合は、最後の設定を使う。
	std::map<SceneObjectId, SceneObjectId> checkpoints;
	std::map<SceneObjectId, float> launches;
	std::set<SceneObjectId> respawns;
	SceneObjectId selectedCamera = 0;
	float cameraBlendSeconds = 0;
	decltype(pendingScene_) requestedScene;
	bool quit = false;
	bool nextPaused = false;
	bool pausedAtFrameStart = false;
	std::vector<ActionSignal> signals;
	std::set<std::pair<SceneObjectId, std::size_t>> occupied;
};

enum class SceneSimulation::CollectedAction { UNHANDLED, HANDLED, FAILED };

SceneSimulation::CollectedAction SceneSimulation::CollectGameAction(TriggerActionBatch &batch, const TriggerAction &action, std::string &error) {
	if (action.IsPauseOperation()) {
		batch.nextPaused =
		    action.operation == TriggerAction::Operation::TOGGLE_PAUSE
		        ? !batch.nextPaused
		        : action.operation ==
		              TriggerAction::Operation::PAUSE_GAME;
		return CollectedAction::HANDLED;
	}

	if (action.operation == TriggerAction::Operation::QUIT_GAME) {
		batch.quit = true;
		return CollectedAction::HANDLED;
	}

	const bool restart = action.operation == TriggerAction::Operation::RESTART_SCENE;
	if (restart || action.operation == TriggerAction::Operation::LOAD_SCENE) {
		if (!restart && action.scenePath.empty()) {
			error = "Load Scene requires a destination scene asset.";
			return CollectedAction::FAILED;
		}

		// 同じ更新に複数の要求があれば、既存の操作順で最後の要求を使用する。
		if (restart) {
			batch.requestedScene = SceneRestartRequest{};
		} else {
			batch.requestedScene = SceneLoadRequest{
			    PathUtils::ResolveFromExecutable(action.scenePath), action.arrivalTag};
		}
		return CollectedAction::HANDLED;
	}
	return CollectedAction::UNHANDLED;
}

SceneSimulation::CollectedAction SceneSimulation::CollectMovementAction(TriggerActionBatch &batch, const ActionSignal &signal, const TriggerAction &action, std::string &error, SceneObjectId *invalidObject) {
	if (action.operation == TriggerAction::Operation::SET_CAMERA) {
		batch.selectedCamera = action.target;
		batch.cameraBlendSeconds = action.cameraBlendSeconds;
		return CollectedAction::HANDLED;
	}

	if (action.operation ==
	    TriggerAction::Operation::LAUNCH_CHARACTER) {
		batch.launches[action.target] = action.launchSpeed;
		return CollectedAction::HANDLED;
	}

	if (action.operation ==
	    TriggerAction::Operation::RESPAWN_CHARACTER) {
		batch.respawns.insert(action.target);
		return CollectedAction::HANDLED;
	}

	if (action.UsesDestination()) {
		const bool settingCheckpoint =
		    action.operation ==
		    TriggerAction::Operation::SET_CHECKPOINT;
		if (!scene_.Contains(action.destination)) {
			error = "Teleport and Set Checkpoint require an existing "
			        "destination.";
			if (invalidObject) {
				*invalidObject = signal.receiver;
			}

			return CollectedAction::FAILED;
		}

		if (settingCheckpoint) {
			batch.checkpoints[action.target] = action.destination;
		} else {
			batch.destinations[action.target] = action.destination;
		}

		return CollectedAction::HANDLED;
	}
	return CollectedAction::UNHANDLED;
}

SceneSimulation::CollectedAction SceneSimulation::CollectPlaybackAction(TriggerActionBatch &batch, const TriggerAction &action, const SceneObject *target, std::string &error, SceneObjectId *invalidObject) {
	if (action.IsMotionPathOperation()) {
		batch.motionPlayback[action.target] =
		    action.operation ==
		            TriggerAction::Operation::PLAY_MOTION_PATH
		        ? SceneMotion::Playback::FORWARD
		    : action.operation ==
		            TriggerAction::Operation::REVERSE_MOTION_PATH
		        ? SceneMotion::Playback::REVERSE
		        : SceneMotion::Playback::PAUSE;
		return CollectedAction::HANDLED;
	}

	if (action.operation == TriggerAction::Operation::PAUSE_ANIMATION_CLIP ||
	    action.operation == TriggerAction::Operation::RESUME_ANIMATION_CLIP) {
		if (!target->animationClip) {
			error = "Animation Clip controls require a target Animation Clip.";
			if (invalidObject)
				*invalidObject = action.target;
			return CollectedAction::FAILED;
		}

		batch.clipPaused[action.target] =
		    action.operation == TriggerAction::Operation::PAUSE_ANIMATION_CLIP;
		return CollectedAction::HANDLED;
	}

	if (action.operation == TriggerAction::Operation::PLAY_ANIMATION_CLIP) {
		batch.clipPaused.erase(action.target);
		// 先頭のマーカーは、ボタン操作と同じ更新で発火させる。
		// 同じクリップは1更新につき一度だけ開始し、循環するマーカーも打ち切る。
		const bool dispatchNow = !batch.pausedAtFrameStart && target->animationClip &&
		    SceneActivity::IsActive(scene_, action.target);
		if (batch.animationClips.try_emplace(action.target, dispatchNow).second &&
		    dispatchNow) {
			QueueClipMarkers(*target, action.target, -1, 0, batch.signals);
		}
		return CollectedAction::HANDLED;
	}

	if (action.IsTransformAnimationOperation()) {
		batch.animationPlayback[action.target] = action.operation;
		return CollectedAction::HANDLED;
	}

	if (action.IsAnimatorOperation()) {
		batch.animatorPlayback[action.target] = action.operation;
		return CollectedAction::HANDLED;
	}
	return CollectedAction::UNHANDLED;
}

SceneSimulation::CollectedAction SceneSimulation::CollectEffectAction(TriggerActionBatch &batch, const ActionSignal &signal, const TriggerAction &action, const SceneObject *target, std::string &error, SceneObjectId *invalidObject) {
	if (action.operation == TriggerAction::Operation::EMIT_PARTICLES) {
		batch.particleBursts.push_back(action.target);
		return CollectedAction::HANDLED;
	}

	if (action.operation ==
	    TriggerAction::Operation::SEND_SCRIPT_MESSAGE) {
		batch.scriptMessages.push_back(
		    {action.target, signal.receiver, action.messageName});
		return CollectedAction::HANDLED;
	}

	if (action.IsAudioOperation()) {
		if (!target->audioSource) {
			error = std::format("Trigger Actions on object ID {} need "
			                    "an Audio Source on target ID {}.",
			                    signal.receiver, action.target);
			if (invalidObject) {
				*invalidObject = signal.receiver;
			}

			return CollectedAction::FAILED;
		}

		batch.audio.push_back(
		    {action.target,
		     action.operation == TriggerAction::Operation::PLAY_AUDIO
		         ? SceneAudioAction::Operation::PLAY
		         : SceneAudioAction::Operation::STOP});

		return CollectedAction::HANDLED;
	}
	return CollectedAction::UNHANDLED;
}

bool SceneSimulation::CollectActionOperation(TriggerActionBatch &batch, const ActionSignal &signal, const TriggerAction &action,
    const SceneObject *target, std::string &error, SceneObjectId *invalidObject) {
	auto status = CollectGameAction(batch, action, error);
	if (status == CollectedAction::UNHANDLED)
		status = CollectMovementAction(batch, signal, action, error, invalidObject);
	if (status == CollectedAction::UNHANDLED)
		status = CollectPlaybackAction(batch, action, target, error, invalidObject);
	if (status == CollectedAction::UNHANDLED)
		status = CollectEffectAction(batch, signal, action, target, error, invalidObject);
	if (status != CollectedAction::UNHANDLED)
		return status == CollectedAction::HANDLED;
	auto entry =
	    batch.requested.try_emplace(action.target, target->active).first;
	switch (action.operation) {
	case TriggerAction::Operation::ENABLE:
		entry->second = true;
		break;
	case TriggerAction::Operation::DISABLE:
		entry->second = false;
		break;
	case TriggerAction::Operation::TOGGLE:
		entry->second = !entry->second;
		break;
	default:
		// 有効状態を変更しない操作は、上の分岐で処理済み。
		break;
	}
	return true;
}

bool SceneSimulation::MatchesSignalAction(
    const TriggerActionBatch &batch, const ActionSignal &signal, const TriggerAction &action,
    std::size_t i, const TriggerFrameInput &frame,
    std::span<const std::string_view> interactionActions) const {
	const auto key = std::pair{signal.receiver, i};
	if (action.event != signal.event ||
	    (!signal.delayElapsed && action.once && batch.fired.contains(key)) ||
	    (!signal.actionIndex &&
	     !MatchesContact(action, scene_.FindObject(signal.other)))) {
		return false;
	}

	if (!signal.delayElapsed &&
	    action.event == TriggerAction::Event::INTERACT) {
		const bool pressed =
		    action.inputAction.empty()
		        ? frame.interactPressed
		        : std::ranges::find(interactionActions, action.inputAction) != interactionActions.end();
		if (!pressed)
			return false;
	}
	return true;
}

bool SceneSimulation::ScheduleDelayedAction(const ActionSignal &signal, std::size_t i,
                                            float delaySeconds, std::string &error,
                                            SceneObjectId *invalidObject) {
	if (delayedActions_.size() >= kMaximumDelayedTriggerActions) {
		error = "Delayed Trigger Actions limit exceeded.";
		if (invalidObject)
			*invalidObject = signal.receiver;
		return false;
	}

	delayedActions_.push_back(
	    {{signal.receiver, signal.event, signal.other, i, true},
	     delaySeconds});
	return true;
}

bool SceneSimulation::CollectSignalActions(TriggerActionBatch &batch, const ActionSignal &signal,
    const std::vector<TriggerAction> &actions, std::size_t firstAction, std::size_t endAction,
    const TriggerFrameInput &frame, std::span<const std::string_view> interactionActions,
    std::string &error, SceneObjectId *invalidObject) {
	for (std::size_t i = firstAction; i < endAction; ++i) {
		const auto &action = actions[i];
		const auto key = std::pair{signal.receiver, i};

		if (!MatchesSignalAction(batch, signal, action, i, frame, interactionActions))
			continue;

		const auto *target = scene_.FindObject(action.target);

		if (!action.IsValid() || (action.UsesTarget() && !target)) {
			error = std::format("Trigger Actions on object ID {} have an "
			                    "invalid action or target.",
			                    signal.receiver);
			if (invalidObject) {
				*invalidObject = signal.receiver;
			}

			return false;
		}

		if ((action.TargetsContactCharacter() && !controllers_.contains(action.target)) ||
		    !MatchesContactCharacter(action, signal.other))
			continue;
		// 履歴は操作の適用に成功したフレームだけ確定する。
		if (action.once) {
			batch.fired.insert(key);
		}

		if (!signal.delayElapsed && action.delaySeconds > 0) {
			if (!ScheduleDelayedAction(signal, i, action.delaySeconds, error, invalidObject))
				return false;
			continue;
		}

		if (!CollectActionOperation(batch, signal, action, target, error, invalidObject))
			return false;
	}
	return true;
}

bool SceneSimulation::CollectTriggerOperations(TriggerActionBatch &batch, const TriggerFrameInput &frame,
    std::span<const std::string_view> interactionActions, std::string &error, SceneObjectId *invalidObject) {
	for (std::size_t signalIndex = 0; signalIndex < batch.signals.size(); ++signalIndex) {
		const auto signal = batch.signals[signalIndex];
		const auto *object = scene_.FindObject(signal.receiver);

		if (!object || !SceneActivity::IsActive(scene_, signal.receiver) ||
		    !object->triggerActions) {
			continue;
		}

		if (!CanReceiveActionEvent(*object, signal.event)) {
			continue;
		}
		const auto &actions = object->triggerActions->actions;
		const auto firstAction = signal.actionIndex.value_or(0);
		if (firstAction >= actions.size())
			continue;
		const auto endAction = signal.actionIndex ? firstAction + 1 : actions.size();

		if (!CollectSignalActions(batch, signal, actions, firstAction, endAction,
		                          frame, interactionActions, error, invalidObject))
			return false;
	}
	return true;
}

bool SceneSimulation::ApplyTriggerActivity(const TriggerActionBatch &batch, std::string &error, SceneObjectId *invalidObject) {
	std::vector<SceneActiveChange> changes;

	for (const auto &[id, active] : batch.requested) {
		if (scene_.FindObject(id)->active != active) {
			changes.push_back({id, active});
		}
	}

	if (!changes.empty()) {
		auto events = frameEvents_;

		if (!SetActive(changes, error, invalidObject)) {
			error = "Trigger Actions could not apply their activity changes: " +
			        error;
			return false;
		}

		// 操作が生成した検知は観察用に残し、操作の実行だけを次の正の時間の更新へ送る。
		std::ranges::copy_if(frameEvents_, std::back_inserter(events),
		                     &TriggerEvent::IsContactChange);

		frameEvents_.swap(events);
	}
	return true;
}

bool SceneSimulation::ApplyTriggerTransformAnimations(
    const TriggerActionBatch &batch, Scene &candidate, std::vector<SceneObjectId> &transformed,
    std::string &error, SceneObjectId *invalidObject) {
	for (const auto &[id, operation] : batch.animationPlayback) {
		const auto before = candidate.FindObject(id)->transform;
		const auto control =
		    operation == TriggerAction::Operation::STOP_TRANSFORM_ANIMATION
		        ? SceneAnimations::Operation::STOP
		    : operation ==
		            TriggerAction::Operation::PAUSE_TRANSFORM_ANIMATION
		        ? SceneAnimations::Operation::PAUSE
		        : SceneAnimations::Operation::PLAY;
		if (!animations_.Control(
		        candidate, id, control, 0,
		        operation ==
		            TriggerAction::Operation::RESTART_TRANSFORM_ANIMATION,
		        error)) {
			error = "Transform Animation Trigger Action failed: " + error;
			if (invalidObject)
				*invalidObject = id;
			return false;
		}
		if (!TransformUtils::AreEqual(before,
		                              candidate.FindObject(id)->transform))
			transformed.push_back(id);
	}
	return true;
}

bool SceneSimulation::ApplyTriggerTeleports(const TriggerActionBatch &batch,
                                            std::string &error, SceneObjectId *invalidObject) {
	if (!batch.destinations.empty()) {
		// 全移動先を変更前のシーンから取得し、親子や相互参照でも順序に依存させない。
		std::map<SceneObjectId, DirectX::XMFLOAT3> positions;
		if (!ResolveActionDestinations(scene_, batch.destinations, positions,
		                               "Teleport destination has an invalid world transform.",
		                               error, invalidObject) ||
		    !ApplyTeleports(positions, error, invalidObject)) {
			return false;
		}
	}
	return true;
}

bool SceneSimulation::ApplyTriggerCameraAndCheckpoints(
    const TriggerActionBatch &batch,
    const std::map<SceneObjectId, DirectX::XMFLOAT3> &checkpointPositions,
    bool changingCamera, std::string &error, SceneObjectId *invalidObject) {
	const auto previousCameraPose = pose_;
	Scene candidate;
	candidate.CopyFrom(scene_);

	for (const auto &[target, position] : checkpointPositions) {
		auto &settings = *candidate.FindObject(target)->respawn;
		settings.useStartPosition = false;
		settings.position = position;
	}

	// 再生シーンだけのPrimaryを切り替え、追従姿勢や他の実行状態を引き継ぐ。
	if (batch.selectedCamera &&
	    !SceneCameraUtils::SetPrimary(candidate, batch.selectedCamera)) {
		error = "Set Camera requires an active target Camera.";
		if (invalidObject)
			*invalidObject = batch.selectedCamera;
		return false;
	}

	std::vector<SceneObjectId> transformed;

	if (!ApplyTriggerTransformAnimations(batch, candidate, transformed, error, invalidObject))
		return false;

	if (!SynchronizeSceneChanges(candidate, transformed, error,
	                             invalidObject)) {
		const char *operation =
		    !checkpointPositions.empty()
		        ? (batch.selectedCamera ? "Set Camera / Set Checkpoint"
		                          : "Set Checkpoint")
		        : "Set Camera";
		error = std::string(batch.animationPlayback.empty() ? operation
		                                              : "Trigger Actions") +
		        " failed: " + error;
		return false;
	}

	if (changingCamera && batch.cameraBlendSeconds > 0) {
		cameraTransition_ =
		    CameraTransition{previousCameraPose, batch.cameraBlendSeconds};
		pose_ = previousCameraPose;
	}
	return true;
}

bool SceneSimulation::ApplyTriggerSceneChanges(const TriggerActionBatch &batch, std::string &error, SceneObjectId *invalidObject) {
	std::map<SceneObjectId, DirectX::XMFLOAT3> checkpointPositions;
	if (!ResolveActionDestinations(scene_, batch.checkpoints, checkpointPositions,
	                               "Checkpoint destination has an invalid world transform.",
	                               error, invalidObject)) {
		return false;
	}

	if (!ApplyTriggerTeleports(batch, error, invalidObject))
		return false;

	if (batch.selectedCamera && !SceneActivity::IsActive(scene_, batch.selectedCamera)) {
		error = "Set Camera requires an active target Camera.";
		if (invalidObject)
			*invalidObject = batch.selectedCamera;
		return false;
	}

	const bool changingCamera = batch.selectedCamera && batch.selectedCamera != camera_;

	if (!checkpointPositions.empty() || changingCamera || !batch.animationPlayback.empty()) {
		return ApplyTriggerCameraAndCheckpoints(batch, checkpointPositions, changingCamera,
		                                        error, invalidObject);
	}
	return true;
}

bool SceneSimulation::ApplyTriggerRespawns(const TriggerActionBatch &batch, std::string &error, SceneObjectId *invalidObject, std::map<SceneObjectId, DirectX::XMFLOAT3> &respawnPositions) {
	for (const auto id : batch.respawns)
		if (const auto spawn = spawns_.find(id); spawn != spawns_.end())
			respawnPositions.emplace(id, spawn->second);
	if (!respawnPositions.empty() &&
	    !ApplyTeleports(respawnPositions, error, invalidObject)) {
		error = "Respawn Character failed: " + error;
		return false;
	}
	if (const auto found = respawnPositions.find(character_); found != respawnPositions.end()) {
		++respawnCount_;
	}
	return true;
}

bool SceneSimulation::ApplyTriggerPlayback(const TriggerActionBatch &batch, std::string &error, SceneObjectId *invalidObject) {
	for (const auto &[id, playback] : batch.motionPlayback) {
		if (!motion_.SetPlayback(id, playback)) {
			error = "Motion Path Trigger Action target is not prepared.";
			if (invalidObject)
				*invalidObject = id;
			return false;
		}
	}

	for (const auto &[id, operation] : batch.animatorPlayback) {
		const auto control =
		    operation == TriggerAction::Operation::STOP_ANIMATOR
		        ? SceneAnimators::Operation::STOP
		    : operation == TriggerAction::Operation::PAUSE_ANIMATOR
		        ? SceneAnimators::Operation::PAUSE
		        : SceneAnimators::Operation::PLAY;
		if (!animators_.Control(scene_, id, control, {}, 0,
		                        operation ==
		                            TriggerAction::Operation::RESTART_ANIMATOR,
		                        error)) {
			error = "Animator Trigger Action failed: " + error;
			if (invalidObject)
				*invalidObject = id;
			return false;
		}
	}
	return true;
}

bool SceneSimulation::ApplyTriggerEffects(const TriggerActionBatch &batch, std::string &error, SceneObjectId *invalidObject) {
	// 移動・有効設定・アニメーションの確定後の発生元の位置を使う。
	for (const auto id : batch.particleBursts) {
		const auto *object = scene_.FindObject(id);

		if (!object || !object->particleEmitter) {
			error = "Emit Particles requires a target with a Particle Emitter.";
			if (invalidObject)
				*invalidObject = id;
			return false;
		}

		if (!particles_.Control(scene_, id, SceneParticles::Operation::EMIT,
		                        object->particleEmitter->burst, false, error)) {
			error = "Emit Particles failed: " + error;
			if (invalidObject)
				*invalidObject = id;
			return false;
		}
	}

	const auto failedMessage = std::ranges::find_if(batch.scriptMessages, [&](const auto &message) {
		return !scripts_.QueueTriggerMessage(scene_, message.receiver, message.sender,
		                                     message.name, error);
	});
	if (failedMessage != batch.scriptMessages.end()) {
		error = "Send Script Message failed: " + error;
		if (invalidObject)
			*invalidObject = failedMessage->sender;
		return false;
	}
	return true;
}

bool SceneSimulation::ApplyTriggerLaunches(const TriggerActionBatch &batch, std::string &error, SceneObjectId *invalidObject, const std::map<SceneObjectId, DirectX::XMFLOAT3> &respawnPositions) {
	for (const auto &[id, speed] : batch.launches) {
		const auto controller = controllers_.find(id);
		if (controller == controllers_.end() || respawnPositions.contains(id))
			continue;
		if (!controller->second.Launch(speed)) {
			error = "Launch Character could not set the vertical speed.";
			if (invalidObject)
				*invalidObject = id;
			return false;
		}
	}
	return true;
}

bool SceneSimulation::ApplyTriggerClips(const TriggerActionBatch &batch, std::string &error, SceneObjectId *invalidObject) {
	for (const auto &[id, startMarkersDispatched] : batch.animationClips) {
		// 先頭マーカーで無効になったクリップは再生しない。
		if (startMarkersDispatched && !SceneActivity::IsActive(scene_, id))
			continue;

		if (!PlayAnimationClip(id, error, !startMarkersDispatched)) {
			if (invalidObject)
				*invalidObject = id;
			return false;
		}
	}

	ApplyClipPauses(batch.clipPaused);
	return true;
}

bool SceneSimulation::CollectFrameTriggerActions(
    TriggerActionBatch &batch, const TriggerFrameInput &frame,
    std::string &error, SceneObjectId *invalidObject) {
	if (!batch.pausedAtFrameStart) {
		// 期限を迎えた予約と前フレームからの通知を、今回の接触より先に処理する。
		CollectQueuedActionSignals(frame.seconds, batch.signals);
		QueueActionSignals(frameEvents_, batch.signals);
	}

	std::array<std::string_view, GameActionBinding::kMaximumCount> pressedNames;
	std::size_t pressedCount = 0;
	for (const auto &input : frame.namedActions) {
		if (input.pressed)
			pressedNames[pressedCount++] = input.name;
	}
	const std::span<const std::string_view> pressedActions{pressedNames.data(), pressedCount};
	// UIに入力を渡した場合も、グローバルな INPUT_PRESSED は元の一覧を使う。
	const auto interactionActions = frame.blockNamedInteraction
	                                    ? std::span<const std::string_view>{}
	                                    : pressedActions;

	if (frame.interactPressed || !interactionActions.empty()) {
		QueueInteractionSignals(batch.signals);
	}

	if (!batch.pausedAtFrameStart)
		QueueOccupancySignals(batch.signals, batch.occupied);
	std::ranges::transform(ui_.GetClicks(), std::back_inserter(batch.signals),
	                       [](SceneObjectId button) {
	                       return ActionSignal{button, TriggerAction::Event::BUTTON_CLICK};
	                       });
	if (const auto button = ui_.GetFocusEntered())
		batch.signals.push_back({button, TriggerAction::Event::BUTTON_FOCUS});
	QueueNamedInputSignals(pressedActions, batch.signals);

	return CollectTriggerOperations(batch, frame, interactionActions, error, invalidObject);
}

bool SceneSimulation::ApplyTriggerActions(
    std::string &error, SceneObjectId *invalidObject, const TriggerFrameInput &frame) {
	error.clear();
	TriggerActionBatch batch;
	batch.fired = firedActions_;
	batch.audio = audioActions_;
	batch.requestedScene = pendingScene_;
	batch.quit = quitRequested_;
	batch.pausedAtFrameStart = gamePaused_;
	batch.nextPaused = batch.pausedAtFrameStart;
	// 今回の時間と接触は、操作前の一時停止状態で決まる。
	if (!CollectFrameTriggerActions(batch, frame, error, invalidObject))
		return false;
	if (!ApplyTriggerActivity(batch, error, invalidObject))
		return false;
	if (!ApplyTriggerSceneChanges(batch, error, invalidObject))
		return false;
	std::map<SceneObjectId, DirectX::XMFLOAT3> respawnPositions;
	if (!ApplyTriggerRespawns(batch, error, invalidObject, respawnPositions))
		return false;
	if (!ApplyTriggerPlayback(batch, error, invalidObject))
		return false;
	if (!ApplyTriggerEffects(batch, error, invalidObject))
		return false;
	if (!ApplyTriggerLaunches(batch, error, invalidObject, respawnPositions))
		return false;
	if (!ApplyTriggerClips(batch, error, invalidObject))
		return false;
	pendingScene_ = std::move(batch.requestedScene);
	quitRequested_ = batch.quit;
	firedActions_.swap(batch.fired);
	if (!batch.pausedAtFrameStart)
		occupiedActions_.swap(batch.occupied);
	gamePaused_ = batch.nextPaused;
	audioActions_.swap(batch.audio);
	return true;
}

bool SceneSimulation::ApplyTeleports(
    const std::map<SceneObjectId, DirectX::XMFLOAT3> &positions,
    std::string &error, SceneObjectId *invalidObject) {
	Scene working;
	working.CopyFrom(scene_);

	if (!SceneHierarchy::SetWorldPositions(working, positions)) {
		error = "Teleport positions cannot be represented in this hierarchy.";
		return false;
	}

	std::vector<SceneObjectId> transformed;

	for (const auto &[id, position] : positions) {
		(void)position;
		transformed.push_back(id);
	}

	return SynchronizeSceneChanges(working, transformed, error, invalidObject);
}

void SceneSimulation::RemapTriggerHistory(const Scene &working,
                                          SceneSimulation &next) const {
	// 削除で詰めたTrigger Actionの添字へ、実行済み・接触中・予約済みの状態を引き継ぐ。
	std::set<std::pair<SceneObjectId, std::size_t>> fired, occupied;
	std::map<std::pair<SceneObjectId, std::size_t>, std::optional<std::size_t>>
	    delayedIndices;
	for (const auto &delayed : delayedActions_)
		delayedIndices.try_emplace(
		    {delayed.signal.receiver, *delayed.signal.actionIndex});
	for (const auto &[id, before] : scene_.GetObjects()) {
		const auto *after = working.FindObject(id);
		if (!after || !before.triggerActions || !after->triggerActions)
			continue;
		const auto &oldActions = before.triggerActions->actions;
		const auto &newActions = after->triggerActions->actions;
		std::size_t current = 0;
		for (std::size_t previous = 0;
		     previous < oldActions.size() && current < newActions.size();
		     ++previous) {
			if (oldActions[previous] != newActions[current])
				continue;
			const auto oldIndex = std::pair{id, previous};
			if (firedActions_.contains(oldIndex))
				fired.emplace(id, current);
			if (occupiedActions_.contains(oldIndex))
				occupied.emplace(id, current);
			if (const auto index = delayedIndices.find(oldIndex);
			    index != delayedIndices.end())
				index->second = current;
			++current;
		}
	}

	next.firedActions_ = std::move(fired);
	next.occupiedActions_ = std::move(occupied);
	for (auto &delayed : next.delayedActions_) {
		auto &signal = delayed.signal;
		const auto mapped = delayedIndices.find({signal.receiver, *signal.actionIndex});
		signal.actionIndex = mapped == delayedIndices.end() ? std::nullopt : mapped->second;
	}
	std::erase_if(next.delayedActions_, [](const DelayedTriggerAction &delayed) {
		return !delayed.signal.actionIndex;
	});
}

bool SceneSimulation::ResetMovedFollowCameras(const Scene &working,
                                               SceneSimulation &next,
                                               std::string &error) const {
	// 追従対象またはカメラの親が移動した場合は、補間せず到着先の姿勢へ同期する。
	const auto moved = [&](SceneObjectId id) {
		return WorldTransformChanged(scene_, working, id).value_or(true);
	};
	std::set<SceneObjectId> followMoved;

	for (const auto id : updateOrder_) {
		const auto *object = working.FindObject(id);
		if (!object || !object->followCamera || !SceneActivity::IsActive(working, id))
			continue;

		const auto target = object->followCamera->target;
		if (!moved(id) && !moved(target) &&
		    !followMoved.contains(id) && !followMoved.contains(target))
			continue;

		next.followPoses_.erase(id);
		std::vector<SceneObjectId> subtree;
		if (!SceneHierarchy::GetSubtree(working, id, subtree)) {
			error = "Teleport Follow Camera hierarchy is invalid.";
			return false;
		}
		followMoved.insert(subtree.begin(), subtree.end());
	}
	return true;
}

bool SceneSimulation::CollectTeleportedObjects(
    const Scene &after, std::span<const SceneObjectId> transformed,
    std::set<SceneObjectId> &teleported, std::string &error) const {
	if (!transformed.empty()) {
		std::vector<SceneObjectId> affected;
		if (!SceneHierarchy::ExpandSelection(scene_, transformed, affected)) {
			error = "Teleport hierarchy is invalid.";
			return false;
		}
		teleported.insert(affected.begin(), affected.end());
	}

	// 追従で移動したColliderとキャラクターも瞬間移動として扱う。
	for (const auto &[id, object] : after.GetObjects()) {
		if (!object.collider || teleported.contains(id))
			continue;
		if (WorldTransformChanged(scene_, after, id).value_or(false)) {
			teleported.insert(id);
		}
	}
	return true;
}

bool SceneSimulation::SynchronizeSceneChanges(
    const Scene &working, std::span<const SceneObjectId> transformed,
    std::string &error, SceneObjectId *invalidObject,
    std::vector<TriggerEvent> *generated) {
	SceneSimulation next;
	next.CopyFrom(*this);
	if (!ResetMovedFollowCameras(working, next, error)) {
		return false;
	}

	// 操作の添字を照合するため、設定処理の前のシーンを保持する。
	Scene candidate;
	candidate.CopyFrom(working);
	// Triggerは瞬間移動した物体を確定してから一度だけ更新する。
	if (!next.Configure(candidate, error, fallbackPose_, invalidObject,
	                    ConfigureMode::KEEP_STATE_DEFER_TRIGGERS)) {
		return false;
	}

	RemapTriggerHistory(working, next);
	std::erase_if(next.audioActions_, [&](const auto &action) {
		return !working.Contains(action.target);
	});
	std::erase_if(next.pendingActionSignals_, [&](const auto &signal) {
		return !working.Contains(signal.receiver);
	});
	std::set<SceneObjectId> teleported;
	if (!CollectTeleportedObjects(next.scene_, transformed, teleported, error)) {
		return false;
	}

	for (auto &[id, controller] : next.controllers_) {
		if (!teleported.contains(id))
			continue;
		auto characterWorld = next.world_;
		if (!characterWorld.RebuildExcludingSubtree(next.scene_, id, nullptr, next.physics_.GetWorld()) ||
		    !controller.Teleport(controller.GetPosition(), characterWorld)) {
			error = "Teleport character destination overlaps a solid collider.";
			if (invalidObject)
				*invalidObject = id;
			return false;
		}
	}

	const std::vector<SceneObjectId> ids(teleported.begin(), teleported.end());
	auto triggers = triggers_;

	if (!triggers.Update(next.scene_, ids)) {
		error = "Teleport trigger shapes are invalid.";
		return false;
	}

	next.triggers_ = std::move(triggers);
	const auto events = next.triggers_.GetEvents();
	next.QueueActionSignals(events, next.pendingActionSignals_);

	for (const auto &event : events) {
		if (event.IsContactChange()) {
			next.frameEvents_.push_back(event);
			if (generated)
				generated->push_back(event);
		}
	}

	AdoptCandidate(next);
	return true;
}
