#include "scene/RuntimeScene.h"
#include "core/EngineContext.h"
#include "core/Logger.h"
#include "gameplay/SceneControls.h"
#include "gameplay/SceneRunDiagnostics.h"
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
		message += std::format("\n{}{}", SceneRunDiagnostics::SourceObject, sourceObject);
	Logger::Error(message, path);
}
}

RuntimeScene::RuntimeScene(const EngineContext &context, GameConfig config,
                           std::optional<GameScriptSaveLocation> saveLocation)
    : input_(context.input), render_(context.render),
      config_(std::move(config)),
      saveLocation_(saveLocation),
      renderer_(simulation_.GetScene(), context.models, context.render),
      audioPlayer_(simulation_.GetScene(), context.audioClips, context.audio) {
	simulation_.SetRigidBodyGravity(config_.rigidBodyGravity);
	ScenePresentation::ConfigureSimulationResources(
	    simulation_, context.models, renderer_, context.audioClips);
}

bool RuntimeScene::Initialize() {
	Scene source;
	std::string error;
	const auto failStartup = [&](std::string_view heading, std::string_view reason,
	                             SceneObjectId object = 0) {
		const auto &path = config_.scenePath;
		LogSceneError(std::format("{}{}\n{}", heading, PathUtils::ToUtf8(path), reason),
		              path, source.Contains(object) ? object : 0);
		return false;
	};

	if (!SceneSerializer::Load(source, config_.scenePath, &error)) {
		return failStartup(SceneRunDiagnostics::StartupLoad, error);
	}

	SceneObjectId inputObject = 0;
	if (!SceneValidation::ValidateInputs(source, config_.actions, error, &inputObject)) {
		return failStartup(SceneRunDiagnostics::StartupPrepare, error, inputObject);
	}

	if (!renderer_.Initialize()) {
		return failStartup(SceneRunDiagnostics::StartupPrepare, "Could not initialize the scene renderer.");
	}
	if (!renderer_.SetFallbackAmbient(config_.lighting.ambient)) {
		return failStartup(SceneRunDiagnostics::StartupPrepare, "Could not apply the game's ambient lighting.");
	}

	if (saveLocation_ && config_.HasPersistentScriptSettings()) {
		scriptSave_.Load(config_, *saveLocation_);
	}

	SceneObjectId sceneObject = 0;
	if (!simulation_.Start(source, error, config_.fallbackCamera, &sceneObject,
	                       scriptSave_.GetSavedData())) {
		return failStartup(SceneRunDiagnostics::StartupPrepare, error, sceneObject);
	}

	SceneObjectId audioObject = 0;
	if (!UpdateAudio(false, ScenePresentation::AudioUpdate::PREPARE_SCENE,
	                 error, audioObject)) {
		return failStartup(SceneRunDiagnostics::StartupPrepare, error, audioObject);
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
	if (!inputActive) {
		// 入力が無効な間はシーンを進めず、名前付き入力とUI操作を解除する。
		actionReader_.Read(config_.actions, keys, nullptr, nullptr, false, config_.input);
		if (!simulation_.IsQuitRequested())
			simulation_.CancelUIInput();
		return true;
	}

	const auto &mouse = input_.GetMouse();
	const auto tunedGamepad = config_.input.ReadGamepad(input_.GetGamepad(), true);
	const auto *gamepad = tunedGamepad ? &*tunedGamepad : nullptr;
	const auto actions = actionReader_.Read(
	    config_.actions, keys, &mouse, gamepad, true, config_.input);

	const auto controls = SceneControls::Read(
	    keys, &mouse, gamepad, config_.input, simulation_.GetCameraPose(),
	    config_.cameraRelativeMovement, simulation_.GetInputCharacterSettings());
	const auto size = render_.GetWindowSize();
	const auto uiInput = UIInputReader::Read(
	    keys, &mouse, gamepad, size[0], size[1], true, true, config_.input.ui);
	return simulation_.UpdateWithControls(seconds, controls, uiInput, actions, &invalidObject,
	                                      config_.actions, config_.frameTimeLimit);
}

bool RuntimeScene::Update(float deltaTime) {
	const bool inputActive = input_.IsActive();
	const auto revision = simulation_.GetSceneRevision();
	SceneObjectId simulationObject = 0;
	const bool advanced = AdvanceGame(deltaTime, inputActive, simulationObject);
	const bool sceneChanged = simulation_.GetSceneRevision() != revision;
	const auto reportSceneError = [&](std::string_view reason, SceneObjectId object) {
		const auto *loaded = simulation_.GetLoadedScenePath();
		const auto &path = loaded ? *loaded : config_.scenePath;
		const auto heading = sceneChanged && loaded ? SceneRunDiagnostics::Destination
		                                            : SceneRunDiagnostics::Running;
		auto message = std::format("{}\n{}{}", reason, heading, PathUtils::ToUtf8(path));
		LogSceneError(std::move(message), path,
		              simulation_.HasSourceObject(object) ? object : 0);
	};

	if (!advanced) {
		if (const auto failed = simulation_.GetFailedSceneDestination()) {
			LogSceneError(simulation_.GetLastUpdateError(), failed->path, failed->objectId);
		} else {
			reportSceneError(simulation_.GetLastUpdateError(), simulationObject);
		}
		return false;
	}
	// 終了要求を出したフレームの進行も保存してから終了する。
	if (inputActive) {
		scriptSave_.Update(config_, simulation_.GetSharedScriptData());
	}
	if (simulation_.IsQuitRequested()) {
		return true;
	}

	std::string audioError;
	SceneObjectId audioObject = 0;
	const auto audioUpdate = ScenePresentation::AudioUpdateForFrame(sceneChanged);
	if (!UpdateAudio(!inputActive, audioUpdate, audioError, audioObject)) {
		reportSceneError(audioError, audioObject);
		return false;
	}

	std::string renderError;
	if (!renderer_.UpdateGameView(simulation_, renderError)) {
		reportSceneError(renderError, 0);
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
