#include "scene/RuntimeScene.h"
#include "core/EngineContext.h"
#include "core/Logger.h"
#include "gameplay/SceneControls.h"
#include "gameplay/SceneValidation.h"
#include "graphics/model/ModelManager.h"
#include "graphics/render/RenderSystem.h"
#include "input/InputSystem.h"
#include "platform/windows/PathUtils.h"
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
	ScenePresentation::ConfigureSimulationResources(
	    simulation_, context.models, renderer_, context.audioClips);
}

bool RuntimeScene::Initialize() {
	Scene source;
	std::string error;
	SceneObjectId invalidObject = 0;
	const auto failStartupPreparation = [&](std::string_view reason) {
		auto message = "Could not prepare startup scene: " + PathUtils::ToUtf8(config_.scenePath) +
		               "\n" + std::string(reason);
		LogSceneError(std::move(message), config_.scenePath,
		              source.Contains(invalidObject) ? invalidObject : 0);
		return false;
	};

	if (!SceneSerializer::Load(source, config_.scenePath, &error)) {
		Logger::Error("Could not load startup scene: " +
		              PathUtils::ToUtf8(config_.scenePath) + "\n" + error);
		return false;
	}

	if (!SceneValidation::ValidateInputs(source, config_.actions, error, &invalidObject)) {
		return failStartupPreparation(error);
	}

	if (!renderer_.Initialize()) {
		return failStartupPreparation("Could not initialize the scene renderer.");
	}
	if (!renderer_.SetFallbackAmbient(config_.lighting.ambient)) {
		return failStartupPreparation("Could not apply the game's ambient lighting.");
	}

	if (saveMode_ != SaveMode::SESSION_ONLY && config_.HasPersistentScriptSettings()) {
		const auto location = saveMode_ == SaveMode::EDITOR_TEST
		                          ? GameScriptSaveLocation::EDITOR_TEST : GameScriptSaveLocation::GAME;
		scriptSave_.Load(config_, location);
	}

	if (!simulation_.Start(source, error, config_.fallbackCamera, &invalidObject,
	                       scriptSave_.GetSavedData()) ||
	    !UpdateAudio(false, ScenePresentation::AudioUpdate::PREPARE_SCENE,
	                 error, invalidObject)) {
		return failStartupPreparation(error);
	}
	return true;
}

bool RuntimeScene::UpdateAudio(bool suspended, ScenePresentation::AudioUpdate update,
                               std::string &error, SceneObjectId &invalidObject) {
	const bool paused = suspended || simulation_.IsGamePaused();
	return ScenePresentation::UpdateAudio(
	    renderer_, audioPlayer_, simulation_.GetCameraPose(), update, paused,
	    simulation_.GetAudioActions(), error, &invalidObject);
}

bool RuntimeScene::AdvanceGame(float seconds, bool inputActive,
                               SceneObjectId &invalidObject) {
	const auto &keys = input_.GetKeyboard();
	const auto &mouse = input_.GetMouse();
	// 機器自体の有効化は起動時に行い、ここではウィンドウの入力状態を使う。
	const auto tunedGamepad = config_.input.ReadGamepad(input_.GetGamepad(), inputActive);
	const auto *gamepad = tunedGamepad ? &*tunedGamepad : nullptr;
	// 非アクティブになったフレームも、名前付き入力の押下履歴は解除する。
	const auto actions = actionReader_.Read(
	    config_.actions, keys, &mouse, gamepad, inputActive, config_.input);

	if (!inputActive) {
		return true;
	}

	const auto controls = SceneControls::Read(
	    keys, &mouse, gamepad, config_.input, simulation_.GetCameraPose(),
	    config_.cameraRelativeMovement, simulation_.GetInputCharacterSettings());
	const auto size = render_.GetWindowSize();
	const auto uiInput = UIInputReader::Read(
	    keys, &mouse, gamepad, size[0], size[1], true, true, config_.input.ui);
	return simulation_.UpdateWithControls(seconds, controls, uiInput, actions, &invalidObject,
	                                      config_.actions, config_.frameTimeLimit);
}

bool RuntimeScene::Update(float seconds) {
	const bool inputActive = input_.IsActive();
	const auto revision = simulation_.GetSceneRevision();
	SceneObjectId invalidObject = 0;

	const bool advanced = AdvanceGame(seconds, inputActive, invalidObject);
	const bool sceneChanged = simulation_.GetSceneRevision() != revision;
	const auto reportSceneError = [&](std::string_view reason) {
		const auto *loaded = simulation_.GetLoadedScenePath();
		const auto &path = loaded ? *loaded : config_.scenePath;
		const bool hasDestination = sceneChanged && loaded;
		auto message = std::string(reason) +
		               (hasDestination ? "\nDestination scene: " : "\nRunning scene: ") +
		               PathUtils::ToUtf8(path);
		LogSceneError(std::move(message), path,
		              simulation_.HasSourceObject(invalidObject) ? invalidObject : 0);
	};

	if (!advanced) {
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
	const auto audioUpdate = sceneChanged ? ScenePresentation::AudioUpdate::PREPARE_SCENE
	                                      : ScenePresentation::AudioUpdate::SYNC;
	if (!UpdateAudio(!inputActive, audioUpdate, audioError, invalidObject)) {
		reportSceneError(audioError);
		return false;
	}

	std::string renderError;
	if (!renderer_.UpdateGameView(simulation_, renderError)) {
		reportSceneError(renderError);
		return false;
	}
	return true;
}

void RuntimeScene::Draw() const {
	if (!simulation_.IsQuitRequested())
		renderer_.Draw();
}

bool RuntimeScene::IsCloseApproved() const {
	return simulation_.IsQuitRequested();
}
