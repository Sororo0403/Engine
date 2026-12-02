#include "SceneTriggerActionsSerializer.h"
#include "gameplay/TriggerActionsComponent.h"
#include "platform/windows/PathUtils.h"

#include <algorithm>
#include <array>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace {
using Json = nlohmann::json;

constexpr std::array kTriggerOperations{
    std::pair{TriggerAction::Operation::ENABLE, "enable"},
    std::pair{TriggerAction::Operation::DISABLE, "disable"},
    std::pair{TriggerAction::Operation::TOGGLE, "toggle"},
    std::pair{TriggerAction::Operation::PLAY_AUDIO, "playAudio"},
    std::pair{TriggerAction::Operation::STOP_AUDIO, "stopAudio"},
    std::pair{TriggerAction::Operation::TELEPORT, "teleport"},
    std::pair{TriggerAction::Operation::SET_CHECKPOINT, "setCheckpoint"},
    std::pair{TriggerAction::Operation::SET_CAMERA, "setCamera"},
    std::pair{TriggerAction::Operation::PLAY_MOTION_PATH, "playMotionPath"},
    std::pair{TriggerAction::Operation::PAUSE_MOTION_PATH, "pauseMotionPath"},
    std::pair{TriggerAction::Operation::REVERSE_MOTION_PATH, "reverseMotionPath"},
    std::pair{TriggerAction::Operation::PLAY_TRANSFORM_ANIMATION, "playTransformAnimation"},
    std::pair{TriggerAction::Operation::RESTART_TRANSFORM_ANIMATION, "restartTransformAnimation"},
    std::pair{TriggerAction::Operation::PAUSE_TRANSFORM_ANIMATION, "pauseTransformAnimation"},
    std::pair{TriggerAction::Operation::STOP_TRANSFORM_ANIMATION, "stopTransformAnimation"},
    std::pair{TriggerAction::Operation::EMIT_PARTICLES, "emitParticles"},
    std::pair{TriggerAction::Operation::PLAY_ANIMATOR, "playAnimator"},
    std::pair{TriggerAction::Operation::RESTART_ANIMATOR, "restartAnimator"},
    std::pair{TriggerAction::Operation::PAUSE_ANIMATOR, "pauseAnimator"},
    std::pair{TriggerAction::Operation::STOP_ANIMATOR, "stopAnimator"},
    std::pair{TriggerAction::Operation::PLAY_ANIMATION_CLIP, "playAnimationClip"},
    std::pair{TriggerAction::Operation::PAUSE_ANIMATION_CLIP, "pauseAnimationClip"},
    std::pair{TriggerAction::Operation::RESUME_ANIMATION_CLIP, "resumeAnimationClip"},
    std::pair{TriggerAction::Operation::SEND_SCRIPT_MESSAGE, "sendScriptMessage"},
    std::pair{TriggerAction::Operation::QUIT_GAME, "quitGame"},
    std::pair{TriggerAction::Operation::RESTART_SCENE, "restartScene"},
    std::pair{TriggerAction::Operation::PAUSE_GAME, "pauseGame"},
    std::pair{TriggerAction::Operation::RESUME_GAME, "resumeGame"},
    std::pair{TriggerAction::Operation::TOGGLE_PAUSE, "togglePause"},
    std::pair{TriggerAction::Operation::LAUNCH_CHARACTER, "launchCharacter"},
    std::pair{TriggerAction::Operation::RESPAWN_CHARACTER, "respawnCharacter"},
    std::pair{TriggerAction::Operation::LOAD_SCENE, "loadScene"},
};

constexpr std::array kTriggerEvents{
    std::pair{TriggerAction::Event::ENTER, "enter"},
    std::pair{TriggerAction::Event::EXIT, "exit"},
    std::pair{TriggerAction::Event::FIRST_ENTER, "firstEnter"},
    std::pair{TriggerAction::Event::LAST_EXIT, "lastExit"},
    std::pair{TriggerAction::Event::BUTTON_CLICK, "buttonClick"},
    std::pair{TriggerAction::Event::BUTTON_FOCUS, "buttonFocus"},
    std::pair{TriggerAction::Event::ANIMATION_CLIP_FINISHED, "animationClipFinished"},
    std::pair{TriggerAction::Event::ANIMATION_CLIP_MARKER, "animationClipMarker"},
    std::pair{TriggerAction::Event::INPUT_PRESSED, "inputPressed"},
    std::pair{TriggerAction::Event::INTERACT, "interact"},
};

constexpr std::array kTriggerContacts{
    std::pair{TriggerAction::Contact::CHARACTER, "character"},
    std::pair{TriggerAction::Contact::DYNAMIC_BODY, "dynamicBody"},
    std::pair{TriggerAction::Contact::ANY, "any"},
};

template <class Enum, std::size_t Count>
const char *WriteTriggerName(
    Enum value, const std::array<std::pair<Enum, const char *>, Count> &names) {
	for (const auto &[entry, name] : names) {
		if (entry == value)
			return name;
	}
	return names.back().second;
}

template <class Enum, std::size_t Count>
std::optional<Enum> ReadTriggerName(
    std::string_view name, const std::array<std::pair<Enum, const char *>, Count> &names) {
	for (const auto &[entry, label] : names) {
		if (name == label)
			return entry;
	}
	return std::nullopt;
}

} // namespace

Json SceneTriggerActionsSerializer::Write(const TriggerActionsComponent &component) {
	Json actions = Json::array();

	const auto writeAction = [](const TriggerAction &action) -> Json {
		return {{"event", WriteTriggerName(action.event, kTriggerEvents)},
		     {"target", action.target},
		     {"operation", WriteTriggerName(action.operation, kTriggerOperations)},
		     {"once", action.once},
		     {"destination", action.destination},
		     {"scene", PathUtils::ToUtf8(action.scenePath)},
		     {"contact", WriteTriggerName(action.contact, kTriggerContacts)},
		     {"contactTag", action.contactTag},
		     {"inputAction", action.inputAction},
		     {"messageName", action.messageName},
		     {"delaySeconds", action.delaySeconds},
		     {"cameraBlendSeconds", action.cameraBlendSeconds},
		     {"arrivalTag", action.arrivalTag},
		     {"launchSpeed", action.launchSpeed},
		     {"clipTime", action.clipTime}};
	};
	std::ranges::transform(component.actions, std::back_inserter(actions), writeAction);

	return {{"actions", std::move(actions)}};
}

TriggerActionsComponent SceneTriggerActionsSerializer::Read(const Json &encoded) {
	const auto &actions = encoded.at("actions");

	if (!actions.is_array() ||
	    actions.size() > TriggerActionsComponent::kMaximumActions) {
		throw std::runtime_error(
		    "Trigger Actionsの操作配列が無効です。");
	}

	TriggerActionsComponent component;

	for (const auto &value : actions) {
		const auto event = ReadTriggerName(value.at("event").get<std::string>(), kTriggerEvents);

		const auto operation = ReadTriggerName(value.at("operation").get<std::string>(), kTriggerOperations);

		if (!event || !operation ||
		    !value.at("destination").is_number_unsigned() ||
		    !value.at("target").is_number_unsigned() ||
		    !value.at("once").is_boolean() ||
		    !value.at("scene").is_string() ||
		    !value.at("delaySeconds").is_number() ||
		    !value.at("cameraBlendSeconds").is_number()) {
			throw std::runtime_error(
			    "Trigger Actionsの操作設定が無効です。");
		}
		const auto contact = ReadTriggerName(value.at("contact").get<std::string>(), kTriggerContacts);
		if (!contact)
			throw std::runtime_error(
			    "Trigger Actionsの接触条件が無効です。");
		component.actions.push_back(
		    {*event,
		     value.at("target").get<SceneObjectId>(),
		     *operation,
		     value.at("once").get<bool>(),
		     value.at("destination").get<SceneObjectId>(),
		     PathUtils::FromUtf8(
		               value.at("scene").get<std::string>()),
		     *contact,
		     value.at("contactTag").get<std::string>(),
		     value.at("inputAction").get<std::string>(),
		     value.at("messageName").get<std::string>(),
		     value.at("delaySeconds").get<float>(),
		     value.at("cameraBlendSeconds").get<float>(),
		     value.at("arrivalTag").get<std::string>(),
		     value.at("launchSpeed").get<float>(),
		     value.at("clipTime").get<float>()});
	}

	return component;
}
