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
	const auto &mouse = input_.GetMouse();
	// 機器自体の有効化は起動時に行い、ここではウィンドウの入力状態を使う。
	const auto tunedGamepad = config_.input.ReadGamepad(input_.GetGamepad(), inputActive);
	const auto *gamepad = tunedGamepad ? &*tunedGamepad : nullptr;
	// 非アクティブになったフレームも、名前付き入力の押下履歴は解除する。
	const auto actions = actionReader_.Read(
	    config_.actions, keys, &mouse, gamepad, inputActive, config_.input);

	if (!inputActive) {
		// 名前付き入力と同じフレームで、実行中のUI操作も解除する。
		if (!simulation_.IsQuitRequested())
			simulation_.CancelUIInput();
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
		auto message = std::format("{}\n{}{}", reason,
		                           hasDestination ? SceneRunDiagnostics::Destination : SceneRunDiagnostics::Running,
		                           PathUtils::ToUtf8(path));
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
