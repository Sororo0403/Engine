#include "gameplay/TriggerActionsInspector.h"
#include "animation/AnimationClipAsset.h"
#include "assets/AssetDragDrop.h"
#include "platform/windows/PathUtils.h"
#include "platform/windows/StringConversion.h"

#include "graphics/ui/ImGuiSystem.h"
#include "history/EditorHistory.h"
#include "scene/Scene.h"
#include <Windows.h>
#include <array>
#include <format>
#include <imgui.h>
#include <imgui_stdlib.h>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <algorithm>
#include <iterator>
#include <utility>

namespace {
/// <summary>
/// 未設定や不在も含め、参照先を名前とIDで識別する
/// </summary>
/// <param name="object">参照先。見つからなければnullptr</param>
/// <param name="id">参照先。0は未設定</param>
/// <returns>表示用の文字列</returns>
std::string TargetLabel(const SceneObject *object, SceneObjectId id) {
	if (id == 0) {
		return "None";
	}

	return std::format("{} (ID {})", object ? object->name : "Missing", id);
}

std::string TargetLabel(const Scene &scene, SceneObjectId id) {
	return TargetLabel(scene.FindObject(id), id);
}

/// <summary>
/// 操作種別の表示名を返す
/// </summary>
/// <param name="operation">表示する種別</param>
/// <returns>Inspectorの項目名</returns>
const char *OperationLabel(TriggerAction::Operation operation) {
	using Operation = TriggerAction::Operation;
	using LabelEntry = std::pair<Operation, const char *>;
	static constexpr LabelEntry labels[] = {
	    {Operation::ENABLE, "Enable"},
	    {Operation::DISABLE, "Disable"},
	    {Operation::TOGGLE, "Toggle"},
	    {Operation::PLAY_AUDIO, "Play Audio"},
	    {Operation::STOP_AUDIO, "Stop Audio"},
	    {Operation::TELEPORT, "Teleport"},
	    {Operation::RESPAWN_CHARACTER, "Respawn Character"},
	    {Operation::LAUNCH_CHARACTER, "Launch Character"},
	    {Operation::SET_CHECKPOINT, "Set Checkpoint"},
	    {Operation::SET_CAMERA, "Set Camera"},
	    {Operation::PLAY_MOTION_PATH, "Play Motion Path"},
	    {Operation::REVERSE_MOTION_PATH, "Reverse Motion Path"},
	    {Operation::PAUSE_MOTION_PATH, "Pause Motion Path"},
	    {Operation::PAUSE_ANIMATION_CLIP, "Pause Animation Clip"},
	    {Operation::RESUME_ANIMATION_CLIP, "Resume Animation Clip"},
	    {Operation::PLAY_ANIMATION_CLIP, "Play Animation Clip"},
	    {Operation::PLAY_TRANSFORM_ANIMATION, "Play Transform Animation"},
	    {Operation::RESTART_TRANSFORM_ANIMATION, "Restart Transform Animation"},
	    {Operation::PAUSE_TRANSFORM_ANIMATION, "Pause Transform Animation"},
	    {Operation::STOP_TRANSFORM_ANIMATION, "Stop Transform Animation"},
	    {Operation::PLAY_ANIMATOR, "Play Animator"},
	    {Operation::RESTART_ANIMATOR, "Restart Animator"},
	    {Operation::PAUSE_ANIMATOR, "Pause Animator"},
	    {Operation::STOP_ANIMATOR, "Stop Animator"},
	    {Operation::SEND_SCRIPT_MESSAGE, "Send Script Message"},
	    {Operation::EMIT_PARTICLES, "Emit Particles"},
	    {Operation::PAUSE_GAME, "Pause Game"},
	    {Operation::RESUME_GAME, "Resume Game"},
	    {Operation::TOGGLE_PAUSE, "Toggle Pause"},
	    {Operation::RESTART_SCENE, "Restart Scene"},
	    {Operation::QUIT_GAME, "Quit Game"},
	    {Operation::LOAD_SCENE, "Load Scene"},
	};
	const auto found = std::ranges::find(labels, operation, &LabelEntry::first);
	return found == std::end(labels) ? "Invalid" : found->second;
}

/// <summary>
/// Trigger Actionsの実行条件を表示名へ変換する
/// </summary>
/// <param name="event">表示する条件</param>
/// <returns>Inspectorの項目名</returns>
const char *EventLabel(TriggerAction::Event event) {
	switch (event) {
	case TriggerAction::Event::ENTER:
		return "Enter";
	case TriggerAction::Event::EXIT:
		return "Exit";
	case TriggerAction::Event::FIRST_ENTER:
		return "First Enter";
	case TriggerAction::Event::LAST_EXIT:
		return "Last Exit";
	case TriggerAction::Event::INTERACT:
		return "Interact";
	case TriggerAction::Event::ANIMATION_CLIP_MARKER:
		return "Animation Clip Marker";
	case TriggerAction::Event::ANIMATION_CLIP_FINISHED:
		return "Animation Clip Finished";
	case TriggerAction::Event::BUTTON_CLICK:
		return "Button Click";
	case TriggerAction::Event::BUTTON_FOCUS:
		return "Button Focus";
	case TriggerAction::Event::INPUT_PRESSED:
		return "Input Pressed";
	}

	return "Invalid";
}

/// <summary>
/// 接触相手の条件をInspectorの表示名へ変換する
/// </summary>
const char *ContactLabel(TriggerAction::Contact contact) {
	switch (contact) {
	case TriggerAction::Contact::ANY:
		return "Any Collider";
	case TriggerAction::Contact::CHARACTER:
		return "Character Controller";
	case TriggerAction::Contact::DYNAMIC_BODY:
		return "Dynamic Rigid Body";
	}

	return "Invalid";
}
bool DrawEvent(TriggerAction &action) {
	bool changed = false;
	if (ImGui::BeginCombo("Event", EventLabel(action.event))) {
		for (const auto event :
		     std::array{TriggerAction::Event::ENTER,
		                TriggerAction::Event::EXIT,
		                TriggerAction::Event::FIRST_ENTER,
		                TriggerAction::Event::LAST_EXIT,
		                TriggerAction::Event::INTERACT,
		                TriggerAction::Event::BUTTON_CLICK,
		                TriggerAction::Event::BUTTON_FOCUS,
		                TriggerAction::Event::ANIMATION_CLIP_FINISHED,
		                TriggerAction::Event::ANIMATION_CLIP_MARKER,
		                TriggerAction::Event::INPUT_PRESSED}) {
			if (ImGui::Selectable(EventLabel(event),
			                      action.event == event) &&
			    action.event != event) {
				action.event = event;
				action.clipTime = 0;
				if (event != TriggerAction::Event::INTERACT &&
				    event != TriggerAction::Event::INPUT_PRESSED)
					action.inputAction.clear();
				if (!action.UsesContact()) {
					action.contact = TriggerAction::Contact::ANY;
					action.contactTag.clear();
				}

				if (!action.AllowsDynamicContact() &&
				    action.contact ==
				        TriggerAction::Contact::DYNAMIC_BODY)
					action.contact = TriggerAction::Contact::ANY;
				changed = true;
			}
		}
		ImGui::EndCombo();
	}
	return changed;
}

bool DrawClipMarker(TriggerAction &action, const SceneObject &object,
                    bool &checkedClipDuration, std::optional<float> &clipDuration) {
	bool changed = false;
	if (action.event == TriggerAction::Event::ANIMATION_CLIP_MARKER) {
		if (!checkedClipDuration && object.animationClip) {
			checkedClipDuration = true;
			if (object.animationClip->usesAsset) {
				AnimationClipComponent clip;
				std::string error;
				if (AnimationClipAsset::Load(object.animationClip->asset, clip, error))
					clipDuration = clip.duration;
			} else {
				clipDuration = object.animationClip->duration;
			}
		}
		changed |= ImGui::DragFloat("Clip Time (s)", &action.clipTime,
		                            .01f, 0.f, clipDuration.value_or(AnimationClipComponent::kMaximumSeconds), "%.3f",
		                            ImGuiSliderFlags_AlwaysClamp);
		if (clipDuration && action.clipTime > *clipDuration) {
			const auto warning = std::format("Marker is past the clip end ({} s).", *clipDuration);
			ImGui::TextWrapped("%s", warning.c_str());
		}
	}
	return changed;
}

bool DrawInput(TriggerAction &action, std::span<const GameActionBinding> inputBindings) {
	bool changed = false;
	const bool interact =
	    action.event == TriggerAction::Event::INTERACT;
	const bool inputPressed = action.event == TriggerAction::Event::INPUT_PRESSED;
	const bool showInputField = !action.inputAction.empty() || !inputBindings.empty();
	const char *defaultInput = interact ? "Default Interact" : "None";
	if ((interact || inputPressed) && showInputField &&
	    ImGui::BeginCombo("Input", action.inputAction.empty()
	                                   ? defaultInput
	                                   : action.inputAction.c_str())) {
		if (ImGui::Selectable(defaultInput,
		                      action.inputAction.empty()) &&
		    !action.inputAction.empty()) {
			action.inputAction.clear();
			changed = true;
		}
		for (const auto &binding : inputBindings) {
			const auto &name = binding.name;
			ImGui::PushID(name.c_str());
			const auto position = ImGui::GetCursorScreenPos();
			if (ImGui::Selectable("##input",
			                      name == action.inputAction) &&
			    name != action.inputAction) {
				action.inputAction = name;
				changed = true;
			}
			ImGui::GetWindowDrawList()->AddText(
			    position, ImGui::GetColorU32(ImGuiCol_Text),
			    name.c_str());
			ImGui::PopID();
		}

		ImGui::EndCombo();
	}
	if (inputPressed && !showInputField)
		ImGui::TextDisabled("Add a named input action in Game Settings.");
	return changed;
}

bool DrawContact(TriggerAction &action) {
	bool changed = false;
	if (action.UsesContact() &&
	    ImGui::BeginCombo("Contact", ContactLabel(action.contact))) {
		for (const auto contact :
		     std::array{TriggerAction::Contact::ANY,
		                TriggerAction::Contact::CHARACTER,
		                TriggerAction::Contact::DYNAMIC_BODY}) {
			if (!action.AllowsDynamicContact() &&
			    contact == TriggerAction::Contact::DYNAMIC_BODY)
				continue;
			if (ImGui::Selectable(ContactLabel(contact),
			                      contact == action.contact) &&
			    contact != action.contact) {
				action.contact = contact;
				changed = true;
			}
		}
		ImGui::EndCombo();
	}
	return changed;
}

bool DrawContactTag(TriggerAction &action, const Scene &scene,
                    std::optional<std::set<std::string_view>> &tags) {
	bool changed = false;
	if (action.UsesContact() &&
	    ImGui::BeginCombo("Contact Tag",
	                      action.contactTag.empty()
	                          ? "Any Tag"
	                          : action.contactTag.c_str())) {
		if (ImGui::Selectable("Any Tag##noTag",
		                      action.contactTag.empty()) &&
		    !action.contactTag.empty()) {
			action.contactTag.clear();
			changed = true;
		}
		if (!tags) {
			tags.emplace();
			for (const auto &[objectId, candidate] : scene.GetObjects()) {
				(void)objectId;
				if (!candidate.tag.empty())
					tags->insert(candidate.tag);
			}
		}
		for (const auto tag : *tags) {
			ImGui::PushID(tag.data(), tag.data() + tag.size());
			const auto position = ImGui::GetCursorScreenPos();

			if (ImGui::Selectable("##tag", tag == action.contactTag) &&
			    tag != action.contactTag) {
				action.contactTag = tag;
				changed = true;
			}

			ImGui::GetWindowDrawList()->AddText(
			    position, ImGui::GetColorU32(ImGuiCol_Text), tag.data(),
			    tag.data() + tag.size());
			ImGui::PopID();
		}

		ImGui::EndCombo();
	}
	return changed;
}

bool CanChooseEffectTarget(const TriggerAction &action, const SceneObject &candidate) {
	if (action.operation ==
	        TriggerAction::Operation::LAUNCH_CHARACTER &&
	    !candidate.character)
		return false;
	if (action.IsAnimatorOperation() && !candidate.animator)
		return false;
	if (action.operation ==
	        TriggerAction::Operation::SEND_SCRIPT_MESSAGE &&
	    (!candidate.script || !candidate.script->enabled ||
	     candidate.script->asset.empty()))
		return false;
	if (action.operation ==
	        TriggerAction::Operation::EMIT_PARTICLES &&
	    !candidate.particleEmitter)
		return false;
	return true;
}

bool CanChooseTarget(const TriggerAction &action, const SceneObject &candidate) {
	if (action.IsAudioOperation() &&
	    !candidate.audioSource) {
		return false;
	}

	if ((action.operation == TriggerAction::Operation::SET_CHECKPOINT ||
	     action.operation == TriggerAction::Operation::RESPAWN_CHARACTER) &&
	    (!candidate.character || !candidate.respawn))
		return false;
	if (action.operation ==
	        TriggerAction::Operation::SET_CAMERA &&
	    !candidate.camera)
		return false;
	if (action.IsMotionPathOperation() &&
	    !candidate.motionPath)
		return false;
	if (action.IsTransformAnimationOperation() &&
	    !candidate.transformAnimation)
		return false;
	return CanChooseEffectTarget(action, candidate);
}

bool DrawTarget(TriggerAction &action, const Scene &scene) {
	bool changed = false;
	if (action.UsesTarget()) {
		const auto target = TargetLabel(scene, action.target);

		if (ImGui::BeginCombo("Target", target.c_str())) {
			if (ImGui::Selectable("None", action.target == 0) &&
			    action.target != 0) {
				action.target = 0;
				changed = true;
			}

			for (const auto &[targetId, candidate] :
			     scene.GetObjects()) {
				if (!CanChooseTarget(action, candidate))
					continue;
				const auto label = TargetLabel(&candidate, targetId);
				if (ImGui::Selectable(label.c_str(),
				                      action.target == targetId) &&
				    action.target != targetId) {
					action.target = targetId;
					changed = true;
				}
			}

			ImGui::EndCombo();
		}
	}
	return changed;
}

bool DrawOperation(TriggerAction &action) {
	bool changed = false;
	if (ImGui::BeginCombo("Operation",
	                      OperationLabel(action.operation))) {
		for (const auto operation : std::array{
		         TriggerAction::Operation::ENABLE,
		         TriggerAction::Operation::DISABLE,
		         TriggerAction::Operation::TOGGLE,
		         TriggerAction::Operation::PLAY_AUDIO,
		         TriggerAction::Operation::STOP_AUDIO,
		         TriggerAction::Operation::TELEPORT,
		         TriggerAction::Operation::SET_CHECKPOINT,
		         TriggerAction::Operation::LAUNCH_CHARACTER,
		         TriggerAction::Operation::RESPAWN_CHARACTER,
		         TriggerAction::Operation::SET_CAMERA,
		         TriggerAction::Operation::PLAY_MOTION_PATH,
		         TriggerAction::Operation::REVERSE_MOTION_PATH,
		         TriggerAction::Operation::PAUSE_MOTION_PATH,
		         TriggerAction::Operation::PLAY_TRANSFORM_ANIMATION,
		         TriggerAction::Operation::PLAY_ANIMATION_CLIP,
		         TriggerAction::Operation::PAUSE_ANIMATION_CLIP,
		         TriggerAction::Operation::RESUME_ANIMATION_CLIP,
		         TriggerAction::Operation::RESTART_TRANSFORM_ANIMATION,
		         TriggerAction::Operation::PAUSE_TRANSFORM_ANIMATION,
		         TriggerAction::Operation::STOP_TRANSFORM_ANIMATION,
		         TriggerAction::Operation::PLAY_ANIMATOR,
		         TriggerAction::Operation::RESTART_ANIMATOR,
		         TriggerAction::Operation::PAUSE_ANIMATOR,
		         TriggerAction::Operation::STOP_ANIMATOR,
		         TriggerAction::Operation::SEND_SCRIPT_MESSAGE,
		         TriggerAction::Operation::EMIT_PARTICLES,
		         TriggerAction::Operation::LOAD_SCENE,
		         TriggerAction::Operation::QUIT_GAME,
		         TriggerAction::Operation::RESTART_SCENE,
		         TriggerAction::Operation::PAUSE_GAME,
		         TriggerAction::Operation::RESUME_GAME,
		         TriggerAction::Operation::TOGGLE_PAUSE}) {
			if (ImGui::Selectable(OperationLabel(operation),
			                      action.operation == operation) &&
			    action.operation != operation) {
				action.operation = operation;

				if (!action.UsesTarget()) {
					action.target = 0;
					action.destination = 0;
				}

				if (operation != TriggerAction::Operation::LOAD_SCENE)
					action.arrivalTag.clear();
				if (operation != TriggerAction::Operation::SET_CAMERA)
					action.cameraBlendSeconds = 0;
				if (operation !=
				    TriggerAction::Operation::SEND_SCRIPT_MESSAGE)
					action.messageName.clear();
				if (!action.AllowsDynamicContact() &&
				    action.contact ==
				        TriggerAction::Contact::DYNAMIC_BODY)
					action.contact = TriggerAction::Contact::ANY;
				changed = true;
			}
		}
		ImGui::EndCombo();
	}
	return changed;
}

bool DrawMessageName(TriggerAction &action) {
	bool changed = false;
	if (action.operation ==
	    TriggerAction::Operation::SEND_SCRIPT_MESSAGE) {
		auto name = action.messageName;
		if (ImGui::InputText("Message Name", &name,
		                     ImGuiInputTextFlags_EnterReturnsTrue) &&
		    (name.empty() || ScriptMessage::IsValidName(name)) &&
		    name != action.messageName) {
			action.messageName = std::move(name);
			changed = true;
		}
	}
	return changed;
}

bool DrawDestination(TriggerAction &action, const Scene &scene) {
	bool changed = false;
	if (action.UsesDestination()) {
		const auto destination = TargetLabel(scene, action.destination);

		if (ImGui::BeginCombo("Destination", destination.c_str())) {
			if (ImGui::Selectable("None", action.destination == 0) &&
			    action.destination != 0) {
				action.destination = 0;
				changed = true;
			}

			for (const auto &[targetId, candidate] :
			     scene.GetObjects()) {
				const auto label = TargetLabel(&candidate, targetId);
				if (ImGui::Selectable(label.c_str(),
				                      action.destination == targetId) &&
				    action.destination != targetId) {
					action.destination = targetId;
					changed = true;
				}
			}

			ImGui::EndCombo();
		}
	}
	return changed;
}

bool MatchesSceneSearch(const std::filesystem::path &path, const std::string &sceneSearch,
                        const std::wstring &search) {
	if (!sceneSearch.empty()) {
		const auto &native = path.native();
		if (search.empty() ||
		    FindStringOrdinal(FIND_FROMSTART, native.c_str(),
		                      static_cast<int>(native.size()), search.c_str(),
		                      static_cast<int>(search.size()), TRUE) < 0) {
			return false;
		}
	}
	return true;
}

bool DrawSceneChoices(TriggerAction &action, std::span<const std::filesystem::path> scenes,
                      std::string &sceneSearch) {
	bool changed = false;
	if (ImGui::IsWindowAppearing()) {
		sceneSearch.clear();
		if (!scenes.empty())
			ImGui::SetKeyboardFocusHere();
	}
	bool submitted = false;
	if (!scenes.empty()) {
		submitted = ImGui::InputTextWithHint(
		    "##SceneSearch", "Search scene paths", &sceneSearch,
		    ImGuiInputTextFlags_EnterReturnsTrue);
		ImGui::SetItemTooltip("Press Enter to select the only matching scene.");
	}
	if (!action.scenePath.empty() && ImGui::Selectable("None")) {
		changed = true;
		action.scenePath.clear();
	}

	const auto search = StringConversion::Utf8ToWide(sceneSearch);
	std::size_t matchCount = 0;
	const std::filesystem::path *firstMatch = nullptr;
	for (const auto &path : scenes) {
		if (!MatchesSceneSearch(path, sceneSearch, search))
			continue;
		if (matchCount++ == 0) {
			firstMatch = &path;
		}
		if (ImGui::Selectable(PathUtils::ToUtf8(path).c_str(),
		                      path == action.scenePath)) {
			changed |= path != action.scenePath;
			action.scenePath = path;
		}
	}
	if (submitted && !sceneSearch.empty() && matchCount == 1) {
		changed |= *firstMatch != action.scenePath;
		action.scenePath = *firstMatch;
		ImGui::CloseCurrentPopup();
	} else if (matchCount == 0) {
		ImGui::TextDisabled("%s", scenes.empty() ? "No scenes available."
		                                         : "No matching scenes.");
	}
	return changed;
}

bool DrawSceneDropActions(const ImGuiSystem &ui, TriggerAction &action,
                          std::filesystem::path &sceneLocationRequest) {
	bool changed = false;
	if (const auto path = AssetDragDrop::AcceptTarget(AssetDragDrop::Kind::SCENE);
	    !path.empty() && path != action.scenePath) {
		action.scenePath = path;
		changed = true;
	}
	if (action.scenePath.empty()) {
		ImGui::SetItemTooltip("Drop a scene asset here.");
	} else {
		ImGui::SetItemTooltip("%s\nDrop a scene asset or right-click for actions.",
		                      PathUtils::ToUtf8(action.scenePath).c_str());
		if (ImGui::BeginPopupContextItem("DestinationSceneActions")) {
			if (ui.MenuItem("Show Scene in Explorer")) {
				sceneLocationRequest = action.scenePath;
			}
			ImGui::EndPopup();
		}
	}
	return changed;
}

bool DrawSceneDestination(const ImGuiSystem &ui, TriggerAction &action,
                          std::span<const std::filesystem::path> scenes,
                          std::filesystem::path &sceneLocationRequest, std::string &sceneSearch) {
	bool changed = false;
	if (action.operation == TriggerAction::Operation::LOAD_SCENE) {
		const auto label =
		    action.scenePath.empty()
		        ? "None"
		        : PathUtils::ToUtf8(action.scenePath.filename());
		const bool showSceneField = !action.scenePath.empty() || !scenes.empty();
		if (showSceneField && ImGui::BeginCombo("Destination Scene", label.c_str())) {
			changed |= DrawSceneChoices(action, scenes, sceneSearch);
			ImGui::EndCombo();
		} else if (showSceneField) {
			changed |= DrawSceneDropActions(ui, action, sceneLocationRequest);
		}
		if (!showSceneField)
			ImGui::TextDisabled("Save a scene in Assets to select a destination.");
		auto tag = action.arrivalTag;
		if (ImGui::InputText("Arrival Tag", &tag,
		                     ImGuiInputTextFlags_EnterReturnsTrue) &&
		    ObjectTag::IsValid(tag) && tag != action.arrivalTag) {
			action.arrivalTag = std::move(tag);
			changed = true;
		}
	}
	return changed;
}

bool DrawCameraBlend(TriggerAction &action) {
	bool changed = false;
	if (action.operation == TriggerAction::Operation::SET_CAMERA) {
		float blend = action.cameraBlendSeconds;
		if (ImGui::InputFloat("Blend (s)", &blend, 0, 0, "%.3f",
		                      ImGuiInputTextFlags_EnterReturnsTrue) &&
		    std::isfinite(blend) && blend >= 0 &&
		    blend <= TriggerAction::kMaximumCameraBlendSeconds &&
		    blend != action.cameraBlendSeconds) {
			action.cameraBlendSeconds = blend;
			changed = true;
		}
	}
	return changed;
}

bool DrawLaunchSpeed(TriggerAction &action) {
	bool changed = false;
	if (action.operation ==
	    TriggerAction::Operation::LAUNCH_CHARACTER) {
		float speed = action.launchSpeed;
		if (ImGui::InputFloat("Launch Speed", &speed, 0, 0, "%.3f",
		                      ImGuiInputTextFlags_EnterReturnsTrue) &&
		    std::isfinite(speed) && speed > 0 &&
		    speed <= CharacterSettings::kMaximumSpeed &&
		    speed != action.launchSpeed) {
			action.launchSpeed = speed;
			changed = true;
		}
	}
	return changed;
}

bool DrawTiming(TriggerAction &action) {
	bool changed = false;
	const auto timingFlags = action.delaySeconds > 0 || action.once
	    ? ImGuiTreeNodeFlags_DefaultOpen : ImGuiTreeNodeFlags_None;
	if (ImGui::TreeNodeEx("Timing", timingFlags)) {
		float delay = action.delaySeconds;
		if (ImGui::InputFloat("Delay (s)", &delay, 0, 0, "%.3f",
		                      ImGuiInputTextFlags_EnterReturnsTrue) &&
		    std::isfinite(delay) && delay >= 0 &&
		    delay <= TriggerAction::kMaximumDelaySeconds &&
		    delay != action.delaySeconds) {
			action.delaySeconds = delay;
			changed = true;
		}
		changed |= ImGui::Checkbox("Once per Scene", &action.once);
		ImGui::TreePop();
	}
	return changed;
}

bool DrawActionHeader(const ImGuiSystem &ui, std::size_t i, std::size_t actionCount,
                      std::optional<std::size_t> &remove,
                      std::optional<std::pair<std::size_t, std::size_t>> &move) {
	const auto title = std::format("Action {}", i + 1);

	const bool actionOpen = ui.CollapsingHeader(title.c_str());
	ImGui::SetItemTooltip("Right-click to reorder or remove this action.");
	if (ImGui::BeginPopupContextItem("TriggerActionOptions")) {
		if (i > 0 && ui.MenuItem("Move Up"))
			move = std::pair{i, i - 1};
		if (i + 1 < actionCount && ui.MenuItem("Move Down"))
			move = std::pair{i, i + 1};
		if (ui.MenuItem("Remove Action"))
			remove = i;
		ImGui::EndPopup();
	}
	return actionOpen;
}

bool UpdateActionList(TriggerActionsComponent &edited, const SceneObject &object,
                      std::optional<std::size_t> remove,
                      std::optional<std::pair<std::size_t, std::size_t>> move) {
	bool changed = false;
	if (remove) {
		edited.actions.erase(edited.actions.begin() +
		                     static_cast<std::ptrdiff_t>(*remove));
		changed = true;
	} else if (move) {
		std::swap(edited.actions[move->first], edited.actions[move->second]);
		changed = true;
	}

	if (edited.actions.size() >= TriggerActionsComponent::kMaximumActions) {
		ImGui::TextDisabled("Maximum of %zu actions reached.",
		                    static_cast<std::size_t>(TriggerActionsComponent::kMaximumActions));
	} else if (ImGui::Button("Add Action")) {
		auto &action = edited.actions.emplace_back();
		if (object.animationClip)
			action.event = TriggerAction::Event::ANIMATION_CLIP_FINISHED;
		else if (object.button && (!object.collider || !object.collider->isTrigger))
			action.event = TriggerAction::Event::BUTTON_CLICK;
		changed = true;
	}
	return changed;
}
} // namespace

bool TriggerActionsInspector::Draw(
    const ImGuiSystem &ui, const Scene &scene, SceneObjectId id,
    SceneObject &object, EditorHistory &history,
    std::filesystem::path &sceneLocationRequest,
    std::span<const std::filesystem::path> scenes,
    std::span<const GameActionBinding> inputBindings) {
	if (!object.triggerActions) {
		return false;
	}
	const bool open = ui.CollapsingHeader("Trigger Actions");
	ImGui::SetItemTooltip("Right-click for component actions.");
	if (ImGui::BeginPopupContextItem("TriggerActionsMenu")) {
		const bool remove = ui.MenuItem("Remove Trigger Actions");
		ImGui::EndPopup();
		if (remove) {
			return history.SetTriggerActions(id, std::nullopt);
		}
	}
	if (!open) {
		return false;
	}

	const auto scope = std::to_string(id);
	ImGui::PushID(scope.c_str());
	ImGui::PushID("TriggerActionsInspector");
	auto edited = *object.triggerActions;
	std::optional<std::set<std::string_view>> tags;

	bool changed = false;
	std::optional<std::size_t> remove;
	std::optional<std::pair<std::size_t, std::size_t>> move;
	std::optional<float> clipDuration;
	bool checkedClipDuration = false;

	for (std::size_t i = 0; i < edited.actions.size(); ++i) {
		ImGui::PushID(static_cast<int>(i));
		const bool actionOpen = DrawActionHeader(ui, i, edited.actions.size(), remove, move);
		if (actionOpen) {
			auto &action = edited.actions[i];
			changed |= DrawEvent(action);

			changed |= DrawClipMarker(action, object, checkedClipDuration, clipDuration);

			changed |= DrawInput(action, inputBindings);
			changed |= DrawContact(action);

			changed |= DrawContactTag(action, scene, tags);
			changed |= DrawTarget(action, scene);

			changed |= DrawOperation(action);

			changed |= DrawMessageName(action);

			changed |= DrawDestination(action, scene);

			changed |= DrawSceneDestination(ui, action, scenes, sceneLocationRequest, sceneSearch_);

			changed |= DrawCameraBlend(action);

			changed |= DrawLaunchSpeed(action);

			changed |= DrawTiming(action);
		}

		ImGui::PopID();
	}

	changed |= UpdateActionList(edited, object, remove, move);

	ImGui::PopID();
	ImGui::PopID();

	return changed && history.SetTriggerActions(id, std::move(edited));
}

namespace {

void DrawActionSummary(const ImGuiSystem &ui, const Scene &scene,
                       const TriggerAction &action, std::size_t index) {
	auto summary = std::format("Action {}: {}", index + 1, EventLabel(action.event));
	if (action.UsesTarget())
		summary += " / " + TargetLabel(scene, action.target);
	summary += std::format(" / {}{}", OperationLabel(action.operation),
	                       action.once ? " / Once" : "");
	ui.Text(summary);
	if (action.UsesContact()) {
		if (action.contactTag.empty())
			ui.Text(std::format("Contact: {}", ContactLabel(action.contact)));
		else
			ui.Text(std::format("Contact: {} / Tag: {}",
			                    ContactLabel(action.contact), action.contactTag));
	}
}

} // namespace

void TriggerActionsInspector::DrawReadOnly(const ImGuiSystem &ui,
                                           const Scene &scene,
                                           const SceneObject &object) const {
	if (!object.triggerActions || !ui.CollapsingHeader("Trigger Actions")) {
		return;
	}

	for (std::size_t i = 0; i < object.triggerActions->actions.size(); ++i) {
		const auto &action = object.triggerActions->actions[i];
		DrawActionSummary(ui, scene, action, i);
		if (action.cameraBlendSeconds > 0)
			ui.Text(std::format("Blend: {:.3f} s", action.cameraBlendSeconds));
		if (action.delaySeconds > 0)
			ui.Text(std::format("Delay: {:.3f} s", action.delaySeconds));
		if (action.event == TriggerAction::Event::INTERACT ||
		    action.event == TriggerAction::Event::INPUT_PRESSED)
			ui.Text("Input: " + (action.inputAction.empty()
			                         ? "Default Interact"
			                         : action.inputAction));
		if (action.operation == TriggerAction::Operation::SEND_SCRIPT_MESSAGE)
			ui.Text("Message: " + action.messageName);
		if (action.operation == TriggerAction::Operation::LOAD_SCENE)
			ui.Text("Scene: " + PathUtils::ToUtf8(action.scenePath));
		if (action.operation == TriggerAction::Operation::LAUNCH_CHARACTER)
			ui.Text(std::format("Launch Speed: {:.3f}", action.launchSpeed));
		if (!action.arrivalTag.empty())
			ui.Text("Arrival Tag: " + action.arrivalTag);
		if (action.UsesDestination()) {
			ui.Text("Destination: " + TargetLabel(scene, action.destination));
		}
	}
}
