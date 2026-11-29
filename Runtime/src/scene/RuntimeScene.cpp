#include "scene/RuntimeScene.h"
#include "core/EngineContext.h"
#include "core/Logger.h"
#include "gameplay/SceneControls.h"
#include "gameplay/SceneValidation.h"
#include "graphics/model/ModelManager.h"
#include "graphics/render/RenderSystem.h"
#include "input/InputSystem.h"
#include "platform/windows/PathUtils.h"
#include "scene/ScenePresentation.h"
#include "scene/SceneSerializer.h"
#include "ui/UIInputReader.h"
#include <format>
#include <optional>
#include <utility>

namespace {
void LogSceneError(std::string message, const std::filesystem::path &path,
                   SceneObjectId sourceObject) {
	if (sourceObject != 0)
		message += std::format("\nSource object ID: {}", sourceObject);
	Logger::Error(message, path);
}
}

RuntimeScene::RuntimeScene(const EngineContext &context, GameConfig config,
                           SaveMode saveMode)
    : input_(context.input), render_(context.render),
      config_(std::move(config)),
      saveMode_(saveMode),
      renderer_(simulation_.GetScene(), context.models, context.render),
      audioPlayer_(simulation_.GetScene(), context.audioClips, context.audio) {
	simulation_.SetRigidBodyGravity(config_.rigidBodyGravity);
	renderer_.ConfigureSimulationResources(simulation_, context.audioClips);
}

bool RuntimeScene::Initialize() {
	Scene source;
	std::string error;
	SceneObjectId invalidObject = 0;
	const auto reportStartupError = [&](std::string_view reason) {
		auto message = "Could not prepare startup scene: " + PathUtils::ToUtf8(config_.scenePath) +
		               "\n" + std::string(reason);
		LogSceneError(std::move(message), config_.scenePath,
		              source.Contains(invalidObject) ? invalidObject : 0);
	};

	if (!SceneSerializer::Load(source, config_.scenePath, &error)) {
		Logger::Error("Could not load startup scene: " +
		              PathUtils::ToUtf8(config_.scenePath) + "\n" + error);
		return false;
	}

	if (!SceneValidation::ValidateInputs(source, config_.actions, error, &invalidObject)) {
		reportStartupError(error);
		return false;
	}

	if (!renderer_.Initialize()) {
		reportStartupError("Could not initialize the scene renderer.");
		return false;
	}
	if (!renderer_.SetFallbackAmbient(config_.lighting.ambient)) {
		reportStartupError("Could not apply the game's ambient lighting.");
		return false;
	}

	if (saveMode_ != SaveMode::SESSION_ONLY && config_.HasPersistentScriptSettings())
		scriptSave_.Load(config_, saveMode_ == SaveMode::EDITOR_TEST);

	if (!simulation_.Start(source, error, config_.fallbackCamera, &invalidObject,
	                       scriptSave_.GetSavedData()) ||
	    !PrepareScenePresentation(simulation_.IsGamePaused(), error, &invalidObject)) {
		reportStartupError(error);
		return false;
	}
	return true;
}

bool RuntimeScene::PrepareScenePresentation(bool paused, std::string &error,
                                            SceneObjectId *invalidObject) {
	return ScenePresentation::Prepare(renderer_, audioPlayer_, simulation_.GetCameraPose(),
	                                  paused, simulation_.GetAudioActions(), error, invalidObject);
}

bool RuntimeScene::UpdateSimulation(float seconds, bool inputActive,
                                    SceneObjectId &invalidObject) {
	const auto &keys = input_.GetKeyboard();
	const auto &mouse = input_.GetMouse();
	const auto tunedGamepad = config_.input.ReadGamepad(
	    input_.GetGamepad(), inputActive);
	const auto *gamepad = tunedGamepad ? &*tunedGamepad : nullptr;
	const auto actions = actionReader_.Read(
	    config_.actions, keys, &mouse,
	    gamepad,
	    inputActive, config_.input);

	if (!inputActive) {
		return true;
	}

	const auto controls = SceneControls::Read(
	    keys, &mouse, gamepad, config_.input, simulation_.GetCameraPose(),
	    config_.cameraRelativeMovement, simulation_.GetInputCharacterSettings());
	const auto size = render_.GetWindowSize();
	const auto uiInput = UIInputReader::Read(
	    keys, &mouse, gamepad, size[0], size[1], true, true, config_.input.ui);
	return simulation_.Update(
	    seconds, controls.character, controls.orbit, uiInput, actions, &invalidObject,
	    std::span<const GameActionBinding>{config_.actions}, config_.frameTimeLimit);
}

bool RuntimeScene::Update(float seconds) {
	const bool inputActive = input_.IsActive();
	const auto revision = simulation_.GetSceneRevision();
	SceneObjectId invalidObject = 0;
	const auto reportSceneError = [&](std::string_view reason) {
		const auto *loaded = simulation_.GetLoadedScenePath();
		const auto &path = loaded ? *loaded : config_.scenePath;
		const bool changed = simulation_.GetSceneRevision() != revision && loaded;
		auto message = std::string(reason) +
		               (changed ? "\nDestination scene: " : "\nRunning scene: ") +
		               PathUtils::ToUtf8(path);
		LogSceneError(std::move(message), path,
		              simulation_.HasSourceObject(invalidObject) ? invalidObject : 0);
	};

	if (!UpdateSimulation(seconds, inputActive, invalidObject)) {
		if (const auto failed = simulation_.GetFailedSceneDestination()) {
			LogSceneError(simulation_.GetLastUpdateError(), failed->path, failed->objectId);
		} else {
			reportSceneError(simulation_.GetLastUpdateError());
		}
		return false;
	}
	if (inputActive) {
		scriptSave_.Update(config_, simulation_.GetSharedScriptData());
	}

	if (simulation_.IsQuitRequested()) {
		return true;
	}

	if (!inputActive)
		simulation_.CancelUIInput();
	std::string audioError;
	const bool sceneChanged = simulation_.GetSceneRevision() != revision;
	const bool audioPaused = !inputActive || simulation_.IsGamePaused();
	if (!ScenePresentation::UpdateAudio(
	        renderer_, audioPlayer_, simulation_.GetCameraPose(), sceneChanged, audioPaused,
	        simulation_.GetAudioActions(), audioError, &invalidObject)) {
		reportSceneError(audioError);
		return false;
	}

	std::string renderError;
	if (!UpdateRendering(renderError)) {
		reportSceneError(renderError);
		return false;
	}
	return true;
}

bool RuntimeScene::UpdateRendering(std::string &error) {
	if (!renderer_.SynchronizeGameView(simulation_, error))
		return false;

	const bool renderReady = renderer_.Update();
	if (!renderReady) {
		error = "Could not prepare the scene for rendering.";
	}
	return renderReady;
}

void RuntimeScene::Draw() const {
	if (!simulation_.IsQuitRequested())
		renderer_.Draw();
}

bool RuntimeScene::IsCloseApproved() const {
	return simulation_.IsQuitRequested();
}
