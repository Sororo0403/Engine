#include "gameplay/EditorPlayMode.h"
#include "gameplay/SceneControls.h"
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
#include <utility>

using ScenePresentation::AudioUpdate;

EditorPlayMode::EditorPlayMode(ModelManager &models, RenderSystem &render,
                               AudioClipManager &clips, AudioSystem &audio)
    : audioPlayer_(session_.GetScene(), clips, audio),
      renderer_(session_.GetScene(), models, render),
      previewRenderer_(preview_.GetScene(), models, render,
                       SceneRenderer::ModelLoadFailure::SKIP),
      render_(render), models_(models) {
	session_.ConfigureResources(models, renderer_, clips);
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

namespace {

void ShowPlaySceneTooltip(const std::filesystem::path &path, bool hasOptions) {
	if (ImGui::BeginItemTooltip()) {
		if (path.empty())
			ImGui::TextUnformatted("Untitled Scene");
		else
			ImGui::TextUnformatted(PathUtils::ToUtf8(path).c_str());
		if (hasOptions)
			ImGui::TextUnformatted("Right-click for play options.");
		ImGui::EndTooltip();
	}
}

} // namespace

EditorPlayMode::Action EditorPlayMode::DrawRunningControls(
    const ImGuiSystem &ui, const std::filesystem::path &runningScene) {
	Action action = Action::NONE;
	if (ui.Button("Stop"))
		action = Action::STOP;
	ShowPlaySceneTooltip(runningScene, false);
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
	return action;
}

EditorPlayMode::Action EditorPlayMode::DrawStartControls(
    const ImGuiSystem &ui, bool canStart, const GameConfig &config,
    const std::filesystem::path &editingScenePath,
    const std::filesystem::path &startupScenePath) {
	Action action = Action::NONE;
	ui.BeginDisabled(!canStart);

	if (ui.Button("Play")) {
		action = Action::PLAY;
	}
	const bool canLoadTestSave = config.HasPersistentScriptSettings();
	const bool hasSeparateStartupScene = !startupScenePath.empty() &&
	    (editingScenePath.empty() ||
	     !PathUtils::IsSameFile(startupScenePath, editingScenePath));
	const bool hasPlayOptions = canLoadTestSave || hasSeparateStartupScene;
	ShowPlaySceneTooltip(editingScenePath, hasPlayOptions);
	if (hasPlayOptions && canStart)
		ImGui::OpenPopupOnItemClick("GameOptions");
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
	return action;
}

EditorPlayMode::Action EditorPlayMode::DrawUI(const ImGuiSystem &ui,
                                              bool canStart,
                                              const GameConfig &config,
                                              const std::filesystem::path &editingScenePath,
                                              const std::filesystem::path &startupScenePath,
                                              const std::filesystem::path &playSourcePath) {
	ClearPreparedGameView();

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

	const auto &runningScene = playSourcePath.empty() ? editingScenePath : playSourcePath;
	auto action = IsPlaying()
	                  ? DrawRunningControls(ui, runningScene)
	                  : DrawStartControls(ui, canStart, config, editingScenePath, startupScenePath);

	if (!DrawGameViewImage(ui)) {
		action = Action::RENDER_ERROR;
	}

	ui.EndWindow();
	return action;
}

bool EditorPlayMode::DrawGameViewImage(const ImGuiSystem &ui) {
	const auto layout = GameViewLayout::Fit(ui.GetContentSize(), gameWidth_, gameHeight_);
	if (!layout) {
		return true;
	}
	if (!texture_) {
		texture_ = render_.CreateRenderTexture(gameWidth_, gameHeight_);
	}
	if (!texture_ || !texture_->Resize(gameWidth_, gameHeight_)) {
		return false;
	}

	const auto cursor = ImGui::GetCursorPos();
	ImGui::SetCursorPos({cursor.x + layout->offset.x, cursor.y + layout->offset.y});
	ui.Image(*texture_, layout->size.x, layout->size.y);
	viewport_ = ui.GetViewportInput();
	visible_ = true;
	return true;
}

namespace {

bool ValidatePlayConfiguration(const Scene &scene, const GameConfig &config,
                               std::string &error, SceneObjectId *invalidObject) {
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

	if (!config.HasValidInputSettings()) {
		error = "Use distinct supported gameplay keys and valid, unique named "
		        "input actions before Play.";
		return false;
	}

	if (!SceneValidation::ValidateInputs(scene, config.actions, error, invalidObject)) {
		return false;
	}
	return true;
}

} // namespace

bool EditorPlayMode::LoadPlayModels(const Scene &scene, std::string &error,
                                    SceneObjectId *invalidObject,
                                    std::filesystem::path *failedModelFile) {
	std::set<std::filesystem::path> checkedModels;
	for (const auto &[id, object] : scene.GetObjects()) {
		if (!object.HasMesh() || (!object.IsRenderable() && !object.mesh->preload))
			continue;

		const auto &modelPath = object.mesh->modelPath;
		if (!checkedModels.insert(modelPath).second ||
		    models_.LoadUpdated(modelPath, failedModelFile)) {
			continue;
		}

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
	return true;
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

	if (!ValidatePlayConfiguration(scene, config, error, invalidObject) ||
	    !LoadPlayModels(scene, error, invalidObject, failedModelFile)) {
		return false;
	}

	std::string initialScriptData = "{}";
	if (!skipTestSave && loadTestSave_ && config.HasPersistentScriptSettings()) {
		std::filesystem::path path;
		if (!config.LoadStartupScriptSettings(GameScriptSaveLocation::EDITOR_TEST,
		                                      path, initialScriptData, error)) {
			if (failedTestSave) {
				*failedTestSave = path;
			}
			return false;
		}
	}

	session_.SetRigidBodyGravity(config.rigidBodyGravity);
	if (!session_.Start(scene, error, fallbackPose, invalidObject,
	                    cameraOverride, std::move(initialScriptData))) {
		return false;
	}

	if (!PrepareStartedSession(error, invalidObject)) {
		return false;
	}

	fallbackAmbient_ = config.lighting.ambient;
	inputBindings_ = config.input;
	actionBindings_ = config.actions;
	cameraRelativeMovement_ = config.cameraRelativeMovement;
	gamepadEnabled_ = config.gamepadEnabled;
	frameTimeLimit_ = config.frameTimeLimit;
	gameWidth_ = config.width;
	gameHeight_ = config.height;
	return true;
}

void EditorPlayMode::ResetPlayFrameState() {
	actionReader_.Reset();
	lastUpdateError_.clear();
	ClearPreparedGameView();
	focusRequested_ = true;
}

void EditorPlayMode::ClearPreparedGameView() {
	preparedFrame_ = PreparedFrame::NONE;
	visible_ = false;
	viewport_ = {};
}

bool EditorPlayMode::Restart(std::string &error,
                             std::filesystem::path *failedScript,
                             SceneObjectId *invalidObject) {
	if (invalidObject) {
		*invalidObject = 0;
	}
	if (!session_.Restart(error, failedScript, invalidObject)) {
		return false;
	}

	return PrepareStartedSession(error, invalidObject);
}

bool EditorPlayMode::PrepareStartedSession(std::string &error,
                                           SceneObjectId *invalidObject) {
	if (!UpdateAudio(false, error, invalidObject, AudioUpdate::PREPARE_SCENE)) {
		if (invalidObject && !session_.HasSourceObject(*invalidObject)) {
			*invalidObject = 0;
		}
		Stop();
		return false;
	}
	ResetPlayFrameState();
	return true;
}

void EditorPlayMode::TogglePause() {
	session_.TogglePause();
	std::string error;
	if (!UpdateAudio(false, error, nullptr))
		lastUpdateError_ = std::move(error);
}

bool EditorPlayMode::IsPlaybackAudioPaused() const {
	return session_.IsPaused() || session_.IsGamePaused();
}

bool EditorPlayMode::UpdateAudio(bool suspended, std::string &error,
                                 SceneObjectId *invalidObject, AudioUpdate update) {
	const bool paused = suspended || IsPlaybackAudioPaused();
	return ScenePresentation::UpdateAudio(
	    renderer_, audioPlayer_, session_.GetCameraPose(),
	    update, paused,
	    session_.GetAudioActions(), error, invalidObject);
}

UIInput EditorPlayMode::ReadGameViewUIInput(const InputSystem &input,
                                           const Gamepad *gamepad,
                                           bool enabled) const {
	auto uiInput = UIInputReader::Read(
	    input.GetKeyboard(), nullptr,
	    gamepad,
	    texture_ ? texture_->GetWidth() : gameWidth_,
	    texture_ ? texture_->GetHeight() : gameHeight_,
	    enabled,
	    viewport_.windowFocused, inputBindings_.ui);
	if (!uiInput.enabled) {
		return uiInput;
	}

	uiInput.pointerValid = viewport_.imagePositionValid;
	uiInput.pointerX = viewport_.imageX;
	uiInput.pointerY = viewport_.imageY;
	if (const auto button = inputBindings_.ui.pointer) {
		if (*button == MouseButton::LEFT) {
			uiInput.pointerPressed = viewport_.leftPressed;
			uiInput.pointerDown = viewport_.leftDown;
		} else {
			const auto &mouse = input.GetMouse();
			uiInput.pointerPressed = viewport_.imageHovered && mouse.IsPressed(*button);
			uiInput.pointerDown = mouse.IsDown(*button);
		}
	}
	return uiInput;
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
	ClearPreparedGameView();
	focusRequested_ = false;
}

struct EditorPlayMode::FrameInput {
	const Mouse *mouse = nullptr;
	std::optional<Gamepad> gamepad;
	std::span<const GameActionState> actions;
	bool gameplayAllowed = false;
	bool uiAllowed = false;
};

EditorPlayMode::FrameInput EditorPlayMode::ReadFrameInput(const InputSystem &input,
                                                          bool inputSuppressed) {
	const auto &io = ImGui::GetIO();
	const bool editorAllowsGameInput =
	    !inputSuppressed && viewport_.applicationFocused &&
	    !viewport_.widgetActive && !io.WantTextInput;
	const bool gameplayInputAllowed = editorAllowsGameInput && viewport_.windowFocused;
	const bool uiInputAllowed = editorAllowsGameInput && visible_;
	const bool namedActionsAllowed =
	    gameplayInputAllowed && visible_ && input.IsActive() && !io.AppFocusLost;
	const auto &keyboard = input.GetKeyboard();
	const auto *gameViewMouse = viewport_.imageHovered ? &input.GetMouse() : nullptr;
	const bool gamepadAllowed = !inputSuppressed && gamepadEnabled_;
	auto tunedGamepad = inputBindings_.ReadGamepad(input.GetGamepad(), gamepadAllowed);
	const auto *gamepad = tunedGamepad ? &*tunedGamepad : nullptr;
	const auto actions = actionReader_.Read(
	    actionBindings_, keyboard, gameViewMouse, gamepad, namedActionsAllowed, inputBindings_);
	return {gameViewMouse, std::move(tunedGamepad), actions, gameplayInputAllowed, uiInputAllowed};
}

bool EditorPlayMode::AdvancePlaySession(float seconds, const InputSystem &input,
                                        const FrameInput &frameInput,
                                        SceneObjectId *invalidObject, bool suspended) {
	if (suspended) {
		session_.CancelUIInput();
		return true;
	}

	const auto &keyboard = input.GetKeyboard();
	const auto *gamepad = frameInput.gamepad ? &*frameInput.gamepad : nullptr;
	const auto controls =
	    frameInput.gameplayAllowed
	        ? SceneControls::Read(keyboard, frameInput.mouse,
	                              gamepad, inputBindings_, session_.GetCameraPose(),
	                              cameraRelativeMovement_, session_.GetInputCharacterSettings())
	        : SceneControls{};
	const auto uiInput = ReadGameViewUIInput(input, gamepad, frameInput.uiAllowed);

	if (!session_.Update(seconds, controls, uiInput, frameInput.actions, invalidObject,
	                     actionBindings_, frameTimeLimit_)) {
		lastUpdateError_ = session_.GetLastUpdateError();
		return false;
	}
	return true;
}

bool EditorPlayMode::FinishPlayFrame(std::uint64_t revision,
                                     SceneObjectId *invalidObject, bool suspended) {
	if (session_.IsQuitRequested()) {
		Stop();
		return true;
	}

	const auto audioUpdate =
	    ScenePresentation::AudioUpdateForFrame(session_.GetSceneRevision() != revision);
	if (!UpdateAudio(suspended, lastUpdateError_, invalidObject, audioUpdate)) {
		return false;
	}

	if (!visible_) {
		return true;
	}

	if (!session_.UpdateGameView(renderer_, texture_->GetWidth(), texture_->GetHeight(),
	                             fallbackAmbient_, lastUpdateError_)) {
		return false;
	}

	preparedFrame_ = PreparedFrame::PLAY;
	return true;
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
	const auto &io = ImGui::GetIO();
	const auto frameInput = ReadFrameInput(input, inputBlocked || suspended);
	const auto &keyboard = input.GetKeyboard();
	if (frameInput.gameplayAllowed && keyboard.IsPressed(Key::ESCAPE) &&
	    !GameActionBinding::UsesKey(actionBindings_, Key::ESCAPE)) {
		Stop();
		return true;
	}

	// Sceneだけが表示されている間も再生し、アプリ全体のフォーカス喪失時は止める。
	const bool pauseOutsideViews =
	    io.AppFocusLost || (!sceneVisible && (!visible_ || !viewport_.applicationFocused));
	if (pauseOutsideViews) {
		session_.CancelUIInput();
		return UpdateAudio(true, lastUpdateError_, invalidObject);
	}

	if (!std::isfinite(seconds) || seconds < 0) {
		return false;
	}

	const auto revision = session_.GetSceneRevision();
	return AdvancePlaySession(seconds, input, frameInput, invalidObject, suspended) &&
	       FinishPlayFrame(revision, invalidObject, suspended);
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
	    !previewRenderer_.SetCamera(preview_.GetPose(), preview_.GetSettings()) ||
	    !previewRenderer_.Update(texture_->GetWidth(), texture_->GetHeight())) {
		return false;
	}

	preparedFrame_ = PreparedFrame::PREVIEW;
	return true;
}

void EditorPlayMode::Draw() const {
	if (!texture_)
		return;

	switch (preparedFrame_) {
	case PreparedFrame::NONE:
		return;
	case PreparedFrame::PREVIEW:
		previewRenderer_.Draw(texture_.get());
		return;
	case PreparedFrame::PLAY:
		if (IsPlaying()) {
			renderer_.Draw(texture_.get());
		}
		return;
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
}
