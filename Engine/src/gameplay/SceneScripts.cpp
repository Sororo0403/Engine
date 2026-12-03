#include "gameplay/SceneScripts.h"
#include "core/Logger.h"
#include "gameplay/CharacterInput.h"
#include "platform/windows/PathUtils.h"
#include "scene/Scene.h"
#include "scene/SceneActivity.h"
#include "scene/SceneDestruction.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <exception>
#include <format>
#include <iterator>
#include <set>
#include <stdexcept>
#include <utility>

namespace {
/// <summary>
/// Luaエラーの原因を物体IDと対応付ける接頭辞を返す
/// </summary>
std::string ScriptErrorPrefix(SceneObjectId id) {
	return std::format("Script object ID {}: ", id);
}

bool CanRunScript(const Scene &scene, SceneObjectId id, const SceneObject &object) {
	return object.script && object.script->enabled && !object.script->asset.empty() &&
	       SceneActivity::IsActive(scene, id);
}
using ScriptPrograms = std::map<std::filesystem::path, LuaScriptProgram>;

const LuaScriptProgram &PrepareProgram(const std::filesystem::path &asset,
                                       ScriptPrograms &programs, std::string &error) {
	auto path = PathUtils::ResolveFromExecutable(asset);
	path.make_preferred();
	if (const auto program = programs.find(path); program != programs.end())
		return program->second;

	std::string source;
	LuaScriptProgram compiled;
	if (!LuaScript::Read(path, source, error) ||
	    !LuaScript::Compile(source, PathUtils::ToUtf8(path), compiled, error))
		throw std::runtime_error(error);
	return programs.emplace(std::move(path), std::move(compiled)).first->second;
}

void PreparePrefabPrograms(const ScenePrefabs &prefabs, std::size_t firstNewPrefab,
                           ScriptPrograms &programs, std::string &error) {
	// 既存のPrefabは先頭に保持され、Luaコードも準備済み。
	for (const auto &source : prefabs.GetScenes().subspan(firstNewPrefab))
		for (const auto &[id, o] : source->GetObjects()) {
			(void)id;
			if (o.script && !o.script->asset.empty())
				PrepareProgram(o.script->asset, programs, error);
		}
}

struct ContactCallbacks {
	const char *enter;
	const char *stay;
	const char *exit;
};

void DispatchScriptContact(const Scene &scene, const auto &event,
                           const ContactCallbacks &callbacks, const auto &canReceive,
                           const auto &invoke) {
	using Type = decltype(event.type);
	const auto [first, second] = event.contact;
	if (event.type != Type::EXIT &&
	    (!scene.Contains(first) || !scene.Contains(second)))
		return;

	const char *callback = event.type == Type::ENTER ? callbacks.enter
	                       : event.type == Type::EXIT ? callbacks.exit
	                                                   : callbacks.stay;
	for (const auto id : std::array{first, second}) {
		if (canReceive(id))
			invoke(id, callback, id == first ? second : first);
	}
}

} // namespace

std::filesystem::path SceneScripts::FindFailedScript(const Scene &scene,
                                                     SceneObjectId id,
                                                     std::string_view error) {
	const auto *object = scene.FindObject(id);
	if (object && object->script && error.starts_with(ScriptErrorPrefix(id))) {
		return object->script->asset;
	}
	return {};
}

void SceneScripts::PruneInstances(const Scene &scene,
                                  std::map<SceneObjectId, Instance> &instances) {
	for (auto i = instances.begin(); i != instances.end();) {
		// 無効化だけではインスタンスを保持し、再有効化時に状態を引き継ぐ。
		const auto *object = scene.FindObject(i->first);
		if (!object || !object->script || object->script->asset.empty() ||
		    object->script->asset != i->second.asset ||
		    object->script->initialState != i->second.initialState)
			i = instances.erase(i);
		else
			++i;
	}
}

bool SceneScripts::Configure(const Scene &scene, bool preserve,
                             std::string &error, SceneObjectId *invalidObject) {
	SceneObjectId current = 0;

	try {
		auto instances =
		    preserve ? instances_ : std::map<SceneObjectId, Instance>{};
		auto programs =
		    preserve ? programs_
		             : std::map<std::filesystem::path, LuaScriptProgram>{};
		auto prefabs = preserve ? prefabs_ : ScenePrefabs{};
		const auto preparedPrefabCount = prefabs.GetScenes().size();
		if (!prefabs.Configure(scene, preserve, error))
			throw std::runtime_error(error);
		PreparePrefabPrograms(prefabs, preparedPrefabCount, programs, error);
		PruneInstances(scene, instances);

		for (const auto &[id, object] : scene.GetObjects()) {
			current = id;
			if (!CanRunScript(scene, id, object) || instances.contains(id))
				continue;
			if (!object.script->IsValid())
				throw std::runtime_error("Lua Script settings are invalid.");
			if (instances.size() >= kMaximumInstances)
				throw std::runtime_error("Lua Script instance limit exceeded.");
			Instance instance;
			instance.program = PrepareProgram(object.script->asset, programs, error);
			instance.asset = object.script->asset;
			instance.initialState = object.script->initialState;
			if (!LuaScript::NormalizeState(object.script->initialState,
			                               instance.state, error))
				throw std::runtime_error(error);
			instances.emplace(id, std::move(instance));
		}

		prefabs_ = std::move(prefabs);
		instances_.swap(instances);
		programs_.swap(programs);

		if (preserve) {
			mailbox_.RemoveMissingReceivers(scene);
		} else {
			mailbox_.Clear();
			pending_.clear();
			logs_.clear();
		}

		error.clear();
		return true;
	} catch (const std::exception &exception) {
		error = ScriptErrorPrefix(current) + exception.what();
		if (invalidObject)
			*invalidObject = current;
		return false;
	}
}

namespace {
void RunLifecycleCallbacks(auto &instances, bool advanceGameplay,
                           const auto &active, const auto &invoke) {
	for (auto &[id, instance] : instances) {
		if (!active(id))
			continue;
		if (!instance.started) {
			invoke(id, "start", 0);
			instance.started = true;
		}

		if (advanceGameplay && active(id))
			invoke(id, "update", 0);
	}
}

void DispatchFrameContacts(const Scene &scene, std::vector<TriggerEvent> &pending,
                           std::span<const TriggerEvent> events,
                           std::span<const CollisionEvent> collisions,
                           const auto &instances, const auto &active, const auto &invoke) {
	const auto canReceiveContact = [&](SceneObjectId id) {
		return instances.contains(id) && active(id);
	};

	auto queued = std::move(pending);
	pending.clear();
	queued.insert(queued.end(), events.begin(), events.end());

	for (const auto &event : queued)
		DispatchScriptContact(scene, event, {"trigger_enter", "trigger_stay", "trigger_exit"},
		                      canReceiveContact, invoke);
	for (const auto &event : collisions)
		DispatchScriptContact(scene, event, {"collision_enter", "collision_stay", "collision_exit"},
		                      canReceiveContact, invoke);
}

void DispatchUIClicks(const Scene &scene, std::span<const SceneObjectId> uiClicks,
                      const auto &instances, const auto &active, const auto &invoke) {
	std::set<SceneObjectId> delivered;

	for (auto id : uiClicks) {
		const auto *object = scene.FindObject(id);
		if (delivered.insert(id).second && instances.contains(id) &&
		    active(id) && object->button && object->button->enabled &&
		    object->button->interactable)
			invoke(id, "click", 0);
	}
}

void DispatchScriptMessages(const auto &incoming, const auto &instances,
                            const auto &active, const auto &invoke) {
	for (const auto &message : incoming) {
		if (instances.contains(message.receiver) &&
		    active(message.receiver) &&
		    instances.at(message.receiver).started)
			invoke(message.receiver, "message", message.sender, &message);
	}
}

void DispatchFrameEvents(
    const Scene &scene, std::vector<TriggerEvent> &pending,
    std::span<const TriggerEvent> events, std::span<const CollisionEvent> collisions,
    std::span<const SceneObjectId> uiClicks, const auto &incoming, const auto &instances,
    const auto &active, const auto &invoke, bool advanceGameplay, bool startOnly) {
	if (advanceGameplay)
		DispatchFrameContacts(scene, pending, events, collisions, instances, active, invoke);

	if (!startOnly)
		DispatchUIClicks(scene, uiClicks, instances, active, invoke);

	DispatchScriptMessages(incoming, instances, active, invoke);
}

void PublishScriptOutputs(const Scene &scene, std::vector<SceneAudioAction> *audioActions,
                          const std::vector<SceneAudioAction> &requestedAudio,
                          std::filesystem::path *sceneRequest, std::filesystem::path &requestedScene,
                          std::string *sharedState, std::string &game) {
	if (audioActions) {
		audioActions->insert(audioActions->end(), requestedAudio.begin(),
		                     requestedAudio.end());
		std::erase_if(*audioActions, [&](const auto &action) {
			const auto *o = scene.FindObject(action.target);
			return !o || !o->audioSource;
		});
	}

	if (sceneRequest && !requestedScene.empty())
		*sceneRequest = std::move(requestedScene);
	if (sharedState)
		sharedState->swap(game);
}
} // namespace

bool SceneScripts::Run(
    Scene &scene, float seconds, const CharacterInput &input,
    std::span<const TriggerEvent> events, bool startOnly, std::string &error,
    SceneObjectId *invalidObject, std::span<const SceneObjectId> uiClicks,
    ScenePhysics *physics, std::span<const CollisionEvent> collisions,
    std::vector<SceneAudioAction> *audioActions,
    std::filesystem::path *sceneRequest, std::string *sharedState,
    std::span<const GameActionState> actions, SceneAnimations *animations,
    SceneParticles *particles, SceneAnimators *animators,
    const UIInput *viewport, const CharacterRuntimeState *character,
    const CameraTransitionView *transitionView,
    std::map<SceneObjectId, bool> *clipPauses) {
	SceneObjectId current = 0;

	try {
		if (!std::isfinite(seconds) || seconds < 0)
			throw std::runtime_error("Script time is invalid.");
		const bool advanceGameplay = !startOnly && seconds > 0;
		logs_.clear();
		auto incoming = mailbox_.BeginStep(!startOnly);
		std::string game = sharedState ? *sharedState : std::string("{}");
		std::size_t callbacks = 0;
		int budget = kFrameInstructions;
		int physicsBudget = kFramePhysicsOperations;
		int sceneBudget = kFrameSceneRequests;
		std::filesystem::path requestedScene;
		int audioBudget = kFrameAudioOperations;
		int animationBudget = 1024;
		int particleBudget = 1024;
		int animatorBudget = 1024;
		std::vector<SceneAudioAction> requestedAudio;
		int destructionBudget = kFrameDestructions;
		std::vector<SceneObjectId> pendingDestructions;
		int spawnBudget = kFrameInstantiations;
		std::size_t objectBudget = kFrameSpawnedObjects;
		const auto active = [&](SceneObjectId id) {
			const auto *o = scene.FindObject(id);
			return o && CanRunScript(scene, id, *o);
		};
		const auto invoke = [&](SceneObjectId id, const char *callback,
		                        SceneObjectId other,
		                        const ScriptMessage *message = nullptr) {
			current = id;
			auto &instance = instances_.at(id);
			if (++callbacks > kMaximumCallbacks)
				throw std::runtime_error(
				    "Script callback count limit exceeded.");
			std::vector<std::string> messages;
			if (!LuaScript::Invoke(
			        instance.program, callback, scene, id, instance.state,
			        (std::min)(seconds, kMaximumFrameSeconds), input, other,
			        messages, error, &budget, physics, &physicsBudget,
			        &prefabs_, &spawnBudget, &objectBudget,
			        &pendingDestructions, &destructionBudget,
			        audioActions ? &requestedAudio : nullptr, &audioBudget,
			        sceneRequest ? &requestedScene : nullptr, &sceneBudget,
			        sharedState ? &game : nullptr, &mailbox_, message, actions,
			        animations, &animationBudget, particles, &particleBudget,
			        animators, &animatorBudget, viewport, character,
			        transitionView, clipPauses))
				throw std::runtime_error(std::format(
				    "{} [{}]: {}", PathUtils::ToUtf8(instance.asset),
				    callback, error));
			if (messages.size() > kMaximumLogs - logs_.size())
				throw std::runtime_error("Script frame log limit exceeded.");
			std::ranges::transform(messages, std::back_inserter(logs_),
			                       [&](auto &line) {
			                       return PendingLog{id, instance.asset, std::move(line)};
			                       });
		};

		RunLifecycleCallbacks(instances_, advanceGameplay, active, invoke);

		DispatchFrameEvents(scene, pending_, events, collisions, uiClicks, incoming,
		                    instances_, active, invoke, advanceGameplay, startOnly);

		if (!SceneDestruction::Apply(scene, pendingDestructions, error))
			throw std::runtime_error(error);
		mailbox_.RemoveMissingReceivers(scene);

		PublishScriptOutputs(scene, audioActions, requestedAudio, sceneRequest,
		                     requestedScene, sharedState, game);
		error.clear();
		return true;
	} catch (const std::exception &exception) {
		error = ScriptErrorPrefix(current) + exception.what();
		if (invalidObject)
			*invalidObject = current;
		return false;
	}
}

bool SceneScripts::QueueTriggerMessage(const Scene &scene,
                                       SceneObjectId receiver,
                                       SceneObjectId sender,
                                       std::string_view name,
                                       std::string &error) {
	if (!instances_.contains(receiver) ||
	    !SceneActivity::IsActive(scene, receiver))
		return true;
	return mailbox_.Enqueue(receiver, sender, name, "{}", error);
}

void SceneScripts::QueueTriggers(std::span<const TriggerEvent> events) {
	if (instances_.empty())
		return;
	std::ranges::copy_if(events, std::back_inserter(pending_),
	                     &TriggerEvent::IsContactChange);
}

std::optional<std::string_view> SceneScripts::GetState(SceneObjectId id) const {
	const auto found = instances_.find(id);
	return found == instances_.end()
	           ? std::nullopt
	           : std::optional<std::string_view>{found->second.state};
}

void SceneScripts::FlushLogs() noexcept {
	for (const auto &[id, sourcePath, message] : logs_) {
		try {
			Logger::Info(std::format("Script (ID {}): {}", id, message), sourcePath);
		} catch (...) {
			// 確定済みのシーンに対するログ出力を失敗扱いにしない。
		}
	}
	logs_.clear();
}
