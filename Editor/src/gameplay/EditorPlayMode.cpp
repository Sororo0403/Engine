#include "gameplay/EditorPlayMode.h"
#include "gameplay/GameplayInput.h"
#include "gameplay/SceneValidation.h"
#include "graphics/model/ModelManager.h"
#include "graphics/render/RenderSystem.h"
#include "graphics/render/RenderTexture.h"
#include "graphics/ui/ImGuiSystem.h"
#include "input/InputSystem.h"
#include "layout/GameViewLayout.h"
#include "platform/windows/PathUtils.h"
#include "ui/UIInputReader.h"
#include <cmath>
#include <optional>
#include <format>
#include <imgui.h>
#include <initializer_list>
#include <set>

EditorPlayMode::EditorPlayMode(ModelManager &models, RenderSystem &render,
                               AudioClipManager &clips, AudioSystem &audio)
    : audioPlayer_(session_.GetScene(), clips, audio),
      renderer_(session_.GetScene(), models, render),
      previewRenderer_(preview_.GetScene(), models, render,
                       SceneRenderer::ModelLoadFailure::SKIP),
      render_(render), models_(models) {
	session_.SetAnimatorModelLoading(
	    [&models](const std::filesystem::path &path, std::string &error) {
		    auto data = models.GetAnimationData(models.Load(path));
		    if (!data)
			    error = "The model has no usable animation data.";
		    else
			    error.clear();
		    return data;
	    });
	session_.SetPrefabResourcePreparation(
	    [this, &clips](auto prefabs, std::string &error) {
		    return renderer_.PreparePrefabResources(prefabs, clips, error);
	    });
}

EditorPlayMode::~EditorPlayMode() = default;

bool EditorPlayMode::Initialize() {
	if (!renderer_.Initialize()) {
		return false;
	}

	if (!previewRenderer_.Initialize()) {
		renderer_.Finalize();
		return false;
	}

	return true;
}

EditorPlayMode::Action EditorPlayMode::DrawUI(const ImGuiSystem &ui,
                                              bool canStart,
                                              const GameConfig &config,
                                              const std::filesystem::path &editingScenePath,
                                              const std::filesystem::path &startupScenePath,
                                              const std::filesystem::path &playSourcePath,
                                              bool canRevealPlayObject) {
	visible_ = false;
	ready_ = false;
	viewport_ = {};

	if (!IsPlaying()) {
		fallbackAmbient_ = config.lighting.ambient;
		gameWidth_ = config.width;
		gameHeight_ = config.height;
	}

	ui.SetNextWindowSize(800, 500);

	const bool focusWindow = focusRequested_;

	if (focusRequested_) {
		ImGui::SetNextWindowCollapsed(false);
		ImGui::SetNextWindowFocus();
		focusRequested_ = false;
	}

	const bool open = ui.BeginWindow("Game");

	if (focusWindow) {
		ui.FocusWindow("Game");
	}

	if (!open) {
		ui.EndWindow();
		return Action::NONE;
	}

	Action action = Action::NONE;

	if (IsPlaying()) {
		const auto &runningScene = playSourcePath.empty() ? editingScenePath : playSourcePath;
		if (ui.Button("Stop"))
			action = Action::STOP;
		const auto sourceLabel = runningScene.empty() ? std::string{"Untitled Scene"}
		                                              : PathUtils::ToUtf8(runningScene);
		if (playSourcePath.empty()) {
			ImGui::SetItemTooltip("%s", sourceLabel.c_str());
		} else {
			ImGui::SetItemTooltip("%s\nRight-click for source scene options.", sourceLabel.c_str());
			ImGui::OpenPopupOnItemClick("RunningGameOptions");
		}
		ImGui::SameLine();
		if (ui.Button(session_.IsPaused() ? "Resume" : "Pause"))
			action = Action::TOGGLE_PAUSE;
		if (session_.IsPaused()) {
			ImGui::SetItemTooltip("Right-click or press F7 to step one frame.");
			ImGui::OpenPopupOnItemClick("PausedGameOptions");
		}
		if (ImGui::BeginPopup("PausedGameOptions")) {
			if (!session_.IsPaused())
				ImGui::CloseCurrentPopup();
			else if (ui.MenuItem("Step", "F7"))
				action = Action::STEP;
			ImGui::EndPopup();
		}
		ImGui::SameLine();
		if (ui.Button("Restart"))
			action = Action::RESTART;
		if (ImGui::BeginPopup("RunningGameOptions")) {
			if (playSourcePath.empty()) {
				ImGui::CloseCurrentPopup();
			} else {
				if (ui.MenuItem(canRevealPlayObject ? "Stop and Show Source Object"
				                                  : "Stop and Open Scene", nullptr, canStart)) {
					action = Action::STOP_AND_OPEN_SCENE;
				}
				ImGui::SetItemTooltip("%s",
				                      PathUtils::ToUtf8(playSourcePath).c_str());
			}

			ImGui::EndPopup();
		}
	} else {
		ui.BeginDisabled(!canStart);

		if (ui.Button("Play")) {
			action = Action::PLAY;
		}
		const auto sourceLabel = editingScenePath.empty() ? std::string{"Untitled Scene"}
		                                                  : PathUtils::ToUtf8(editingScenePath);
		const bool canLoadTestSave = config.HasPersistentScriptSettings();
		const bool hasSeparateStartupScene = !startupScenePath.empty() &&
		    (editingScenePath.empty() ||
		     !PathUtils::IsSameFile(startupScenePath, editingScenePath));
		const bool hasPlayOptions = canLoadTestSave || hasSeparateStartupScene;
		if (hasPlayOptions) {
			ImGui::SetItemTooltip("%s\nRight-click for play options.", sourceLabel.c_str());
			if (canStart)
				ImGui::OpenPopupOnItemClick("GameOptions");
		} else {
			ImGui::SetItemTooltip("%s", sourceLabel.c_str());
		}
		if (ImGui::BeginPopup("GameOptions")) {
			if (canLoadTestSave) {
				ui.Checkbox("Load Test Save", loadTestSave_);
				ImGui::SetItemTooltip("Read the exported game's Editor test save at Play. Changes stay in memory.");
			}

			if (hasSeparateStartupScene) {
				std::error_code status;
				const bool available =
				    std::filesystem::is_regular_file(
				        PathUtils::ResolveFromExecutable(startupScenePath), status);
				if (ui.MenuItem("Play Startup Scene", nullptr, available)) {
					action = Action::PLAY_STARTUP;
				}
				if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip |
				                         ImGuiHoveredFlags_AllowWhenDisabled)) {
					ImGui::SetTooltip(available ? "Start a new play session in %s."
					                            : "Scene file is unavailable.\n%s",
					                  PathUtils::ToUtf8(startupScenePath).c_str());
				}
			}
			if (!hasPlayOptions) {
				ImGui::CloseCurrentPopup();
			}

			ImGui::EndPopup();
		}
		ui.EndDisabled();
	}

	{
		const auto layout =
		    GameViewLayout::Fit(ui.GetContentSize(), gameWidth_, gameHeight_);

		if (layout) {
			if (!texture_) {
				texture_ = render_.CreateRenderTexture(gameWidth_, gameHeight_);
			}

			if (texture_ && texture_->Resize(gameWidth_, gameHeight_)) {
				const auto cursor = ImGui::GetCursorPos();
				ImGui::SetCursorPos(
				    {cursor.x + layout->offset.x, cursor.y + layout->offset.y});
				ui.Image(*texture_, layout->size.x, layout->size.y);
				viewport_ = ui.GetViewportInput();
				visible_ = true;
			} else {
				action = Action::RENDER_ERROR;
			}
		}
	}

	ui.EndWindow();
	return action;
}

bool EditorPlayMode::Start(const Scene &scene, std::string &error,
                           const CameraPose &fallbackPose,
                           const GameConfig &config,
                           SceneObjectId *invalidObject,
                           SceneObjectId cameraOverride,
                           std::optional<std::filesystem::path> *failedTestSave,
                           std::filesystem::path *failedModelFile,
                           bool skipTestSave) {
	if (invalidObject) {
		*invalidObject = 0;
	}
	if (failedTestSave) {
		failedTestSave->reset();
	}
	if (failedModelFile) {
		failedModelFile->clear();
	}

	if (!GameConfig::IsValidWindowDimension(config.width) ||
	    !GameConfig::IsValidWindowDimension(config.height)) {
		error = std::format("Game resolution must be between {} and {} pixels.",
		                    GameConfig::kMinimumWindowDimension,
		                    GameConfig::kMaximumWindowDimension);
		return false;
	}

	if (!config.lighting.IsValid()) {
		error = "Choose valid lighting before Play.";
		return false;
	}

	if (!config.input.IsValid() ||
	    !GameActionBinding::IsValid(config.actions)) {
		error = "Use distinct supported gameplay keys and valid, unique named "
		        "input actions before Play.";
		return false;
	}

	const auto inputIssues =
	    SceneValidation::InspectInputs(scene, config.actions);
	if (!inputIssues.empty()) {
		error = inputIssues.front().message;
		if (invalidObject)
			*invalidObject = inputIssues.front().objectId;
		return false;
	}

	std::set<std::filesystem::path> checkedModels;
	for (const auto &[id, object] : scene.GetObjects()) {
		if (object.HasMesh() && (object.IsRenderable() || object.mesh->preload) &&
		    checkedModels.insert(object.mesh->modelPath).second &&
		    !models_.LoadUpdated(object.mesh->modelPath, failedModelFile)) {
			error = std::format("Could not load the model for object \"{}\" "
			                    "(ID {}). Repair its Mesh before Play.",
			                    object.name, id);
			if (failedModelFile && !failedModelFile->empty()) {
				error += "\nFile to check: " + PathUtils::ToUtf8(*failedModelFile);
			}
			if (invalidObject) {
				*invalidObject = id;
			}

			return false;
		}
	}

	std::string initialScriptData = "{}";
	if (!skipTestSave && loadTestSave_ && config.HasPersistentScriptSettings()) {
		const auto path = config.GetScriptSettingsPath(true);
		if (path.empty()) {
			error = "The Editor test save location is unavailable.";
		}
		if (path.empty() || !config.LoadScriptSettings(path, initialScriptData, error)) {
			if (failedTestSave) {
				*failedTestSave = path;
			}
			return false;
		}
	}

	session_.SetLegacyLighting(config.lighting);
	session_.SetRigidBodyGravity(config.rigidBodyGravity);
	if (!session_.Start(scene, error, fallbackPose, invalidObject,
	                    cameraOverride, std::move(initialScriptData))) {
		return false;
	}

	if (!renderer_.PrepareSceneModels(error, invalidObject) ||
	    !audioPlayer_.Start(session_.GetCameraPose(),
	                        session_.IsPaused() || session_.IsGamePaused(),
	                        error, invalidObject, session_.GetAudioActions())) {
		Stop();
		return false;
	}

	lastUpdateError_.clear();
	fallbackAmbient_ = config.lighting.ambient;
	inputBindings_ = config.input;
	actionBindings_ = config.actions;
	actionReader_.Reset();
	cameraRelativeMovement_ = config.cameraRelativeMovement;
	gamepadEnabled_ = config.gamepadEnabled;
	frameTimeLimit_ = config.frameTimeLimit;
	gameWidth_ = config.width;
	gameHeight_ = config.height;
	ready_ = false;
	visible_ = false;
	viewport_ = {};
	focusRequested_ = true;
	return true;
}

bool EditorPlayMode::Restart(std::string &error, bool currentScene,
                             std::filesystem::path *failedScript,
                             SceneObjectId *invalidObject) {
	if (invalidObject) {
		*invalidObject = 0;
	}
	if (!session_.Restart(error, currentScene, failedScript, invalidObject)) {
		return false;
	}

	actionReader_.Reset();

	if (!renderer_.PrepareSceneModels(error, invalidObject) ||
	    !audioPlayer_.Start(session_.GetCameraPose(),
	                        session_.IsPaused() || session_.IsGamePaused(),
	                        error, invalidObject, session_.GetAudioActions())) {
		if (invalidObject && !session_.HasSourceObject(*invalidObject)) {
			*invalidObject = 0;
		}
		Stop();
		return false;
	}
	lastUpdateError_.clear();
	ready_ = false;
	visible_ = false;
	viewport_ = {};
	focusRequested_ = true;
	return true;
}

void EditorPlayMode::TogglePause() {
	session_.TogglePause();
	std::string error;
	if (!audioPlayer_.Update(session_.GetCameraPose(),
	                         session_.IsPaused() || session_.IsGamePaused(),
	                         error, nullptr, session_.GetAudioActions()))
		lastUpdateError_ = std::move(error);
}

void EditorPlayMode::RequestStep() {
	session_.RequestStep();
}

bool EditorPlayMode::IsPaused() const {
	return session_.IsPaused();
}

void EditorPlayMode::Stop() {
	actionReader_.Reset();
	renderer_.ClearPrefabResources();
	audioPlayer_.Stop();
	session_.Stop();
	ready_ = false;
	visible_ = false;
	focusRequested_ = false;
	viewport_ = {};
}

bool EditorPlayMode::Update(float seconds, const InputSystem &input,
                            bool inputBlocked, bool sceneVisible,
                            SceneObjectId *invalidObject, bool suspended) {
	if (invalidObject) {
		*invalidObject = 0;
	}

	if (!IsPlaying()) {
		return true;
	}

	lastUpdateError_.clear();
	inputBlocked = inputBlocked || suspended;
	const bool actionsEnabled =
	    !inputBlocked && visible_ && input.IsActive() &&
	    viewport_.windowFocused && viewport_.applicationFocused &&
	    !viewport_.widgetActive && !ImGui::GetIO().AppFocusLost &&
	    !ImGui::GetIO().WantTextInput;
	const auto &rawGamepad = input.GetGamepad();
	const auto tunedGamepad = !inputBlocked && gamepadEnabled_ && rawGamepad.IsConnected()
	    ? std::optional{rawGamepad.WithDeadZones(
	          inputBindings_.leftStickDeadZone, inputBindings_.rightStickDeadZone)}
	    : std::nullopt;
	const auto *gamepad = tunedGamepad ? &*tunedGamepad : nullptr;
	const auto actions = actionReader_.Read(
	    actionBindings_, input.GetKeyboard(),
	    viewport_.imageHovered ? &input.GetMouse() : nullptr,
	    gamepad, actionsEnabled,
	    inputBindings_.axisPressThreshold,
	    inputBindings_.axisReleaseThreshold);
	const auto *movementCamera =
	    cameraRelativeMovement_ ? &session_.GetCameraPose() : nullptr;
	const auto controls =
	    inputBlocked
	        ? CharacterInput{}
	        : GameplayInput::Read(
	              input.GetKeyboard(), viewport_, ImGui::GetIO().WantTextInput,
	              inputBindings_, movementCamera, gamepad,
	              session_.GetInputCharacterSettings());

	if (!inputBlocked && viewport_.windowFocused &&
	    viewport_.applicationFocused && !viewport_.widgetActive &&
	    !ImGui::GetIO().WantTextInput) {
		const auto &keys = input.GetKeyboard();

		if (keys.IsPressed(Key::ESCAPE) &&
		    !GameActionBinding::UsesKey(actionBindings_, Key::ESCAPE)) {
			Stop();
			return true;
		}
	}

	// Sceneだけが表示されている間も再生し、アプリ全体のフォーカス喪失時は止める。
	if ((!visible_ && !sceneVisible) || ImGui::GetIO().AppFocusLost ||
	    (!sceneVisible && !viewport_.applicationFocused)) {
		session_.CancelUIInput();
		return audioPlayer_.Update(session_.GetCameraPose(), true,
		                           lastUpdateError_, invalidObject,
		                           session_.GetAudioActions());
	}

	if (!std::isfinite(seconds) || seconds < 0) {
		return false;
	}

	const auto revision = session_.GetSceneRevision();
	if (suspended) {
		session_.CancelUIInput();
	} else {
		const auto cameraControls =
		    inputBlocked
		        ? OrbitCameraInput{}
		        : GameplayInput::ReadOrbit(
		              input.GetMouse(), viewport_, ImGui::GetIO().WantTextInput,
		              gamepad, inputBindings_.camera);
		auto uiInput = UIInputReader::Read(
		    input.GetKeyboard(), nullptr,
		    gamepad,
		    texture_ ? texture_->GetWidth() : gameWidth_,
		    texture_ ? texture_->GetHeight() : gameHeight_,
		    !inputBlocked && visible_ && viewport_.applicationFocused &&
		        !viewport_.widgetActive && !ImGui::GetIO().WantTextInput,
		    viewport_.windowFocused, inputBindings_.ui);
		if (uiInput.enabled) {
			uiInput.pointerValid = viewport_.imagePositionValid;
			uiInput.pointerX = viewport_.imageX;
			uiInput.pointerY = viewport_.imageY;
			if (const auto button = inputBindings_.ui.pointer) {
				uiInput.pointerPressed = *button == MouseButton::LEFT ? viewport_.leftPressed
				    : viewport_.imageHovered && input.GetMouse().IsPressed(*button);
				uiInput.pointerDown = *button == MouseButton::LEFT ? viewport_.leftDown
				    : input.GetMouse().IsDown(*button);
			}
		}

		if (!session_.Update(seconds, controls, cameraControls, uiInput, actions,
		                            invalidObject, std::span<const GameActionBinding>{actionBindings_}, frameTimeLimit_)) {
			lastUpdateError_ = session_.GetLastUpdateError();
			return false;
		}
	}

	if (session_.IsQuitRequested()) {
		Stop();
		return true;
	}

	if (session_.GetSceneRevision() != revision) {
		if (!renderer_.PrepareSceneModels(lastUpdateError_, invalidObject) ||
		    !audioPlayer_.Start(session_.GetCameraPose(),
		                        session_.IsPaused() || session_.IsGamePaused(),
		                        lastUpdateError_, invalidObject,
		                        session_.GetAudioActions()))
			return false;
	} else {
		if (!audioPlayer_.Update(session_.GetCameraPose(),
		                         suspended || session_.IsPaused() || session_.IsGamePaused(),
		                         lastUpdateError_, invalidObject,
		                         session_.GetAudioActions()))
			return false;
	}

	if (!visible_) {
		return true;
	}

	std::vector<AnimatorDrawPose> poses;
	if (!session_.GetAnimatorPoses(poses, lastUpdateError_) ||
	    !renderer_.SetAnimatorPoses(std::move(poses)))
		return false;
	std::vector<ParticleDrawBatch> particles;
	if (!session_.GetParticles(particles, lastUpdateError_))
		return false;
	renderer_.SetParticles(std::move(particles));
	if (!renderer_.SetUIButtonVisuals(session_.GetUI().GetVisuals()) ||
	    !renderer_.SetFallbackAmbient(fallbackAmbient_) ||
	    !renderer_.SetCameraPose(session_.GetCameraPose()) ||
	    !renderer_.SetCameraSettings(session_.GetCameraSettings()) ||
	    !renderer_.Update(texture_->GetWidth(), texture_->GetHeight())) {
		return false;
	}

	previewFrame_ = false;
	ready_ = true;
	return true;
}

bool EditorPlayMode::ReloadCanvasImage(const std::filesystem::path &path,
                                       std::string &error) {
	return previewRenderer_.ReloadCanvasImage(path, error) &&
	       renderer_.ReloadCanvasImage(path, error);
}

bool EditorPlayMode::UpdatePreview(const Scene &scene,
                                   const CameraPose &fallback) {
	if (IsPlaying() || !visible_ || !texture_) {
		return true;
	}

	// 無効なカメラでは過去のシーンを捨て、空のワールドを描画して古い画像を残さない。
	preview_.Prepare(scene, fallback);

	if (!previewRenderer_.SetFallbackAmbient(fallbackAmbient_) ||
	    !previewRenderer_.SetCameraPose(preview_.GetPose()) ||
	    !previewRenderer_.SetCameraSettings(preview_.GetSettings()) ||
	    !previewRenderer_.Update(texture_->GetWidth(), texture_->GetHeight())) {
		return false;
	}

	previewFrame_ = true;
	ready_ = true;
	return true;
}

void EditorPlayMode::Draw() const {
	if (ready_ && texture_) {
		if (previewFrame_) {
			previewRenderer_.Draw(texture_.get());
		} else if (IsPlaying()) {
			renderer_.Draw(texture_.get());
		}
	}
}

const EditorPlaySession &EditorPlayMode::GetSession() const {
	return session_;
}

void EditorPlayMode::Finalize() {
	Stop();
	texture_.reset();
	renderer_.Finalize();
	previewRenderer_.Finalize();
	preview_.Reset();
	previewFrame_ = false;
}
