#include "scene/EditorScene.h"
#include "camera/CameraFrustum.h"
#include "scene/SceneActivity.h"
#include "scene/SceneHierarchy.h"
#include "ui/UIObjects.h"

#include "assets/AssetFolders.h"
#include "assets/AssetUsage.h"
#include "platform/windows/ShellUtils.h"
#include "assets/ModelPlacement.h"
#include "scene/PrefabSerializer.h"
#include "assets/PrefabInstances.h"
#include "assets/ScenePlacement.h"
#include "camera/CameraObjects.h"
#include "camera/ObjectFrameBounds.h"
#include "core/EngineContext.h"
#include "core/Logger.h"
#include "gameplay/PlayShortcuts.h"
#include "gameplay/SceneScripts.h"
#include "graphics/model/ModelManager.h"
#include "graphics/render/RenderSystem.h"
#include "graphics/render/RenderTexture.h"
#include "graphics/ui/ImGuiSystem.h"
#include "history/EditorHistory.h"
#include "input/InputSystem.h"
#include "input/Key.h"
#include "math/MathUtils.h"
#include "math/Ray.h"
#include "math/TransformUtils.h"
#include "physics/ColliderUtils.h"
#include "platform/windows/PathUtils.h"
#include "scene/PrimitiveObjects.h"
#include "scene/Scene.h"
#include "scene/SceneObjects.h"
#include "selection/SelectionFrustum.h"

#include <algorithm>
#include <ranges>
#include <array>
#include <cmath>
#include <exception>
#include <format>
#include <imgui.h>
#include <limits>
#include <span>
#include <stdexcept>
#include <system_error>
#include <utility>
#include <vector>

namespace {
/// <summary>
/// 指定先が存在しない場合に、選択画面で開ける最も近い親を探す
/// </summary>
std::filesystem::path FindExistingDirectory(std::filesystem::path directory) {
	std::error_code error;
	while (!directory.empty() && !std::filesystem::is_directory(directory, error)) {
		auto parent = directory.parent_path();
		if (parent == directory) {
			return {};
		}
		directory = std::move(parent);
	}
	return directory;
}

std::filesystem::path SceneFileStem(const std::filesystem::path &path) {
	const auto stem = path.empty() ? std::filesystem::path(L"Untitled") : path.stem();
	return PathUtils::HasExtension(stem, ".scene") ? stem.stem() : stem;
}

/// <summary>
/// 履歴内で同じ名前が並ぶ場合は、場所まで表示して選び分けられるようにする
/// </summary>
std::string RecentPathName(const std::filesystem::path &path,
                           std::span<const std::filesystem::path> recent) {
	const auto name = path.filename();
	const bool repeated = std::ranges::any_of(recent, [&](const auto &other) {
		return other != path && other.filename() == name;
	});
	return PathUtils::ToUtf8(name.empty() || repeated ? path : name);
}

} // namespace

EditorScene::EditorScene(const EngineContext &context)
    : ui_(context.ui), input_(context.input), models_(context.models),
      materials_(context.render.GetMaterials()),
      renderer_(document_.GetScene(), context.models, context.render,
                SceneRenderer::ModelLoadFailure::SKIP),
      playMode_(context.models, context.render, context.audioClips,
                context.audio),
      playSceneRenderer_(playMode_.GetSession().GetScene(), context.models,
                         context.render),
      sceneViewPanel_(context.render) {
}

EditorScene::~EditorScene() = default;

bool EditorScene::Initialize() {
	renderer_.SetScreenUIEnabled(false);
	playSceneRenderer_.SetScreenUIEnabled(false);

	if (!ui_.EnableDocking()) {
		return false;
	}

	if (!renderer_.Initialize() || !playMode_.Initialize() ||
	    !playSceneRenderer_.Initialize()) {
		return false;
	}

	gizmo_.Cancel();
	gizmoEditActive_ = false;
	performancePanel_.Reset();
	playStatePanel_.Reset();
	playInputWasActive_ = false;
	preferences_ = EditorPreferences{};
	canSavePreferences_ = preferences_.Load();
	exportConfig_ = preferences_.gameExport;
	assetSources_ = preferences_.assets;
	recentScenes_.Clear();

	for (auto it = preferences_.recentScenes.rbegin();
	     it != preferences_.recentScenes.rend(); ++it) {
		recentScenes_.Add(*it);
	}

	showGrid_ = preferences_.showGrid;
	sceneGrid_.SetSettings(preferences_.grid);
	showObjectMarkers_ = preferences_.showObjectMarkers;
	showSelectedColliders_ = preferences_.showSelectedColliders;
	gizmo_.SetSnapSettings(preferences_.snap);
	gizmo_.SetSnapping(preferences_.snapping);
	gizmo_.SetOperation(preferences_.operation);
	gizmo_.SetSpace(preferences_.space);
	gizmo_.SetPivotMode(preferences_.pivotMode);

	cameraController_.Reset();
	cameraController_.SetSettings(preferences_.camera);
	sceneProjection_ = preferences_.sceneProjection;

	stage_ = DialogStage::IDLE;
	pendingAction_ = EditorAction::NONE;
	exitQueued_ = false;
	closeApproved_ = false;
	errorOpenRequested_ = false;
	errorMessage_.clear();
	errorScriptPath_.clear();
	errorActionMessage_.clear();
	errorObjectId_ = 0;

	project_ = ProjectDocument{};
	document_.SetProjectRoot({});
	document_.New();
	sceneCheckPanel_.Reset();
	frameRequest_ = FrameRequest::NONE;
	selection_.Clear();
	ClearPlaySelection();

	hierarchyPanel_.Clear();
	pendingPlayCamera_ = 0;
	inspectorPanel_.Clear();
	assetsPanel_.Clear();

	// 未接続の保存先も保持し、別のフォルダへ取り込んでしまうことを防ぐ。
	assets_ = AssetDatabase(assetSources_.GetDirectory());

	if (assets_.Refresh()) {
		assetSources_.Select(assets_.GetRootDirectory());
	}

	clipboard_.Clear();

	recoveryElapsed_ = 0;
	recoveryWasDirty_ = false;
	pendingRecoveryPath_.clear();
	restoredRecoveryPath_.clear();
	recoverySourceFile_.reset();
	std::string recoveryError;

	const bool recoveryReady =
	    recovery_.Initialize(L"config/recovery", recoveryError);

	if (!recoveryReady) {
		Logger::Error("EditorScene::Recovery: " + recoveryError);
	}

	if (!preferences_.lastProject.empty()) {
		SwitchProject(preferences_.lastProject, false, true);
	}

	startupProjectPicker_ = stage_ == DialogStage::OPEN_PROJECT;
	if (recoveryReady && stage_ == DialogStage::IDLE &&
	    project_.GetRoot().empty()) {
		ShowRecovery(true);
	}

	Logger::Info("EditorSceneを初期化しました。");
	return true;
}

bool EditorScene::HasUncapturedPlayShortcutInput() {
	return !ui_.IsTextInputActive() && !ImGui::IsAnyItemActive() &&
	       !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId |
	                                        ImGuiPopupFlags_AnyPopupLevel) &&
	       !gizmo_.IsUsing() && !gizmoEditActive_ &&
	       !sceneViewPanel_.IsSelecting() && !document_.GetHistory().IsEditing() &&
	       !ImGui::IsMouseDown(ImGuiMouseButton_Left) &&
	       !ImGui::IsMouseDown(ImGuiMouseButton_Right) &&
	       !ImGui::IsMouseDown(ImGuiMouseButton_Middle);
}

EditorPlayMode::Action EditorScene::ReadPlayFrameAction(EditorAction action) {
	const auto &playSession = playMode_.GetSession();
	const auto *loadedPlayScene = playSession.GetLoadedScenePath();
	const std::filesystem::path noPlaySource;
	const auto &playSource = loadedPlayScene ? *loadedPlayScene
	                         : playMode_.IsPlaying() && !playUsesEditingScene_
	                             ? playInitialScenePath_
	                             : noPlaySource;
	auto playAction = playMode_.DrawUI(ui_, !IsBusy(), exportConfig_,
	                                   document_.GetFilePath(),
	                                   project_.GetStartupScene(), playSource);
	const bool playShortcutEnabled =
	    input_.IsActive() && playInputWasActive_ && !exitQueued_ &&
	    action == EditorAction::NONE && !cameraSettingsRequested_ &&
	    !gridSettingsRequested_ && stage_ == DialogStage::IDLE &&
	    HasUncapturedPlayShortcutInput();

	playInputWasActive_ = input_.IsActive();

	if (playAction == EditorPlayMode::Action::NONE) {
		playAction =
		    PlayShortcuts::Read(input_.GetKeyboard(), playMode_.IsPlaying(),
		                        playMode_.IsPaused(), playShortcutEnabled);
	}

	return playAction;
}

SceneObjectId EditorScene::TakePendingPlayCamera(EditorAction action, EditorPlayMode::Action &playAction) {
	const auto requestedCamera =
	    std::exchange(pendingPlayCamera_, SceneObjectId{0});
	const bool useRequestedCamera =
	    requestedCamera != 0 && playAction == EditorPlayMode::Action::NONE &&
	    action == EditorAction::NONE && !IsBusy() && !playMode_.IsPlaying() &&
	    !exitQueued_;

	if (useRequestedCamera) {
		playAction = EditorPlayMode::Action::PLAY;
	}

	return useRequestedCamera ? requestedCamera : 0;
}

void EditorScene::ApplyPlayFrameAction(EditorAction action, EditorPlayMode::Action playAction) {
	const auto requestedCamera = TakePendingPlayCamera(action, playAction);

	if (playAction == EditorPlayMode::Action::STOP) {
		playMode_.Stop();
	}

	if (playAction == EditorPlayMode::Action::RENDER_ERROR) {
		playMode_.Stop();
		ShowError("Could not create or resize the Game render target.");
	}

	if ((playAction == EditorPlayMode::Action::PLAY ||
	     playAction == EditorPlayMode::Action::PLAY_STARTUP) &&
	    !IsBusy()) {
		const auto path = playAction == EditorPlayMode::Action::PLAY_STARTUP
		                      ? project_.GetStartupScene()
		                      : std::filesystem::path{};
		StartPlay(path, requestedCamera);
	}

	if (playAction == EditorPlayMode::Action::RESTART && playMode_.IsPlaying()) {
		RestartPlay();
	}

	if (playAction == EditorPlayMode::Action::TOGGLE_PAUSE) {
		playMode_.TogglePause();
	} else if (playAction == EditorPlayMode::Action::STEP) {
		playMode_.RequestStep();
	}
}

void EditorScene::UpdatePlaySelectionState() {
	if (!playMode_.IsPlaying() && playSelectionActive_) {
		ClearPlaySelection();
	}

	if (playMode_.IsPlaying() && !playSelectionActive_) {
		try {
			if (playUsesEditingScene_) {
				const auto ids = selection_.GetIds();
				playSelection_.Set(
				    std::vector<SceneObjectId>(ids.begin(), ids.end()));
			}
			playHierarchyPanel_.Clear();
			playSelectionActive_ = true;
		} catch (const std::exception &error) {
			Logger::Error(
			    std::format("EditorScene::PlaySelection: {}", error.what()));
			playMode_.Stop();
			ShowError("Could not prepare runtime selection. Your editing scene "
			          "is unchanged.");
		}
	}
}

bool EditorScene::OpenRuntimeConsoleScript() {
	const auto script = consolePanel_.Draw(ui_, !IsBusy(), true);
	if (!script.path.empty()) {
		std::string error;
		if (scriptEditorDialog_.ShowEdit(script.path, error, script.diagnostic,
		                                 script.diagnosticPath)) {
			playMode_.Stop();
			ClearPlaySelection();
			stage_ = DialogStage::EDIT_SCRIPT;
		} else {
			ShowError(std::move(error));
		}
		UpdateDialogs();
		return true;
	}
	return false;
}

void EditorScene::DrawRuntimeInspectorAndState(const Scene &runtime) {
	if (const auto copied = inspectorPanel_.DrawReadOnly(
	        ui_, playMode_.GetSession().GetScene(),
	        playSelection_.GetActiveId(),
	        playMode_.GetSession().GetScriptState(
	            playSelection_.GetActiveId()))) {
		if (!clipboard_.CopyTransform(*copied)) {
			ShowError("Could not copy an invalid runtime Transform.");
		}
	}

	ui_.BeginDisabled(IsBusy());
	const auto stateObject =
	    playStatePanel_.Draw(ui_, playMode_.GetSession(), playInitialScenePath_);
	ui_.EndDisabled();

	if (!IsBusy() && playMode_.IsPlaying() && playSelectionActive_ &&
	    runtime.Contains(stateObject)) {
		try {
			playSelection_.SelectOnly(stateObject);
			playHierarchyPanel_.RequestReveal(stateObject);
		} catch (const std::exception &error) {
			Logger::Error(std::format(
			    "EditorScene::SelectPlayStateObject: {}", error.what()));
			ShowError("Could not select the runtime object.");
		}
	}
}

bool EditorScene::UpdatePlayingFrame(float deltaTime, EditorAction action) {
	playFrame_ = true;

	if (OpenRuntimeConsoleScript()) {
		return true;
	}
	controlsPanel_.Draw();
	const auto &runtime = playMode_.GetSession().GetScene();
	const auto hierarchy =
	    playHierarchyPanel_.Draw(ui_, runtime, playSelection_, false);

	if (hierarchy.action == HierarchyPanel::Action::FRAME_SELECTED) {
		action = EditorAction::FRAME_SELECTED;
	}

	ui_.BeginDisabled(true);
	assetsPanel_.Draw(ui_, assets_);
	historyPanel_.Draw(ui_, document_.GetHistory(), false);
	ui_.EndDisabled();

	const auto previousRevision = playMode_.GetSession().GetSceneRevision();
	SceneObjectId playErrorObject = 0;
	if (!sceneViewPanel_.DrawUI(ui_, gizmo_,
	                            TransformGizmo::SelectionMode::SINGLE,
	                            false)) {
		playMode_.Stop();
		ShowError("Could not create or resize the Scene render target.");
	} else if (!playMode_.Update(deltaTime, input_,
	                             sceneViewPanel_.GetInput().windowFocused ||
	                                 hierarchy.windowFocused,
	                             sceneViewPanel_.GetRenderTexture() != nullptr,
	                             &playErrorObject, IsBusy())) {
		ReportPlayUpdateFailure(playErrorObject, previousRevision);
	}

	SynchronizePlayScene();

	if (playMode_.IsPlaying() &&
	    !UpdatePlaySceneView(deltaTime, action, hierarchy.windowFocused)) {
		playMode_.Stop();
		ShowError("Play stopped because Scene rendering failed. Your "
		          "editing scene is unchanged.");
	}

	DrawRuntimeInspectorAndState(runtime);

	performancePanel_.Draw(ui_);

	if (windowFocusRequest_) {
		ui_.FocusWindow(windowFocusRequest_);
	}

	DrawGridSettings();
	UpdateDialogs();

	if (!playMode_.IsPlaying()) {
		ClearPlaySelection();
	}

	return true;
}

void EditorScene::OpenFailedPlayScene(const PlayFailureReplay &replay) {
	const auto path = *replay.failedScene;
	const auto object = replay.failedObject;
	const auto &editingPath = document_.GetFilePath();
	const bool alreadyOpen = path.empty()
	                             ? editingPath.empty()
	                             : !editingPath.empty() && PathUtils::IsSameFile(editingPath, path);
	if (alreadyOpen) {
		FinishEdit();
		if (object != 0) {
			RevealReferenceObject(object);
		}
	} else if (!path.empty()) {
		pendingOpenPath_ = path;
		StartAction(EditorAction::OPEN_PATH, object);
	}
}

bool EditorScene::ApplyConsoleReplayRequest(const ConsolePanel::Request &consoleScript, const PlayFailureReplay *replay) {
	if (consoleScript.openFailedScene && replay && replay->failedScene &&
	    consoleScript.logId == replay->logId) {
		OpenFailedPlayScene(*replay);
		UpdateDialogs();
		return true;
	}
	if (consoleScript.retryPlay && playFailureReplay_ &&
	    consoleScript.logId == playFailureReplay_->logId) {
		const auto retry = *playFailureReplay_;
		StartPlay(retry.path, retry.camera, true,
		          consoleScript.playWithoutTestSave && retry.failedTestSave);
		UpdateDialogs();
		return true;
	}
	return false;
}

bool EditorScene::DrawEditingConsole(EditorAction action, ConsolePanel::Request &consoleScript) {
	const auto *replay = !IsBusy() && action == EditorAction::NONE && playFailureReplay_
	                         ? &*playFailureReplay_ : nullptr;
	consoleScript = consolePanel_.Draw(
	    ui_, !IsBusy(), false, replay ? replay->logId : 0,
	    replay ? replay->path : std::filesystem::path{},
	    replay ? replay->scriptPath : std::filesystem::path{},
	    replay ? replay->failedScene : std::nullopt,
	    replay && replay->failedTestSave);
	return ApplyConsoleReplayRequest(consoleScript, replay);
}

struct EditorScene::EditingFrame {
	EditorScene &editor;
	Scene &scene;
	EditorHistory &history;
	EditorAction action;
	bool wasBusy;
	ConsolePanel::Request consoleScript;
	SceneCheckPanel::Request checkedRequest;
	HierarchyPanel::Result hierarchyRequest;
	PrefabInspector::Request prefabRequest;
	const InspectorPanel::ObjectRequest &objectRequest;
	const InspectorPanel::ModelRequest &modelRequest;
	const InspectorPanel::VisibilityRequest &visibilityRequest;
	SceneObjectId colliderFitRequest = 0;
	SceneObjectId sceneOpenObject = 0;
	std::filesystem::path requestedModelPath;
	std::filesystem::path requestedPrefab;
	std::optional<std::size_t> historyRequest;
	const SceneViewPanel::AssetDropRequest &modelDrop;
	const SceneViewPanel::AssetDropRequest &sceneDrop;
	bool hasCheckRequest = false;
	bool hasPrefabRequest = false;
	bool hasObjectRequest = false;
	bool hasAssetDrop = false;

	EditingFrame(EditorScene &editor, EditorAction action, ConsolePanel::Request consoleScript)
	    : editor(editor), scene(editor.document_.GetScene()), history(editor.document_.GetHistory()),
	      action(action), wasBusy(editor.IsBusy()), consoleScript(std::move(consoleScript)),
	      objectRequest(editor.inspectorPanel_.GetObjectRequest()),
	      modelRequest(editor.inspectorPanel_.GetModelRequest()),
	      visibilityRequest(editor.inspectorPanel_.GetVisibilityRequest()),
	      modelDrop(editor.sceneViewPanel_.GetModelDrop()), sceneDrop(editor.sceneViewPanel_.GetObjectDrop()) {}

	bool CanApplyPanelRequest();
	void DrawSceneCheck();
	void DrawInspector();
	bool DrawPanels();
	void ApplyPrefabRequest();
	void ApplyAssetRenameRequest();
	void ApplyAssetCopyRequest(const AssetsPanel::MoveRequest &paste);
	void ApplyAssetFileRequests();
	void ApplyAssetReferenceRequest();
	void ApplyPrefabAppendRequest();
	void ApplyOpenSceneRequest();
	void ApplyScriptRequest();
	void ApplyClipRequest();
	void ApplyAssetCreationRequests();
	void ApplyHierarchyRequest();
	void ApplyObjectAndReloadRequests();
	bool CanReadHistoryOrShortcut();
	void ApplyHistoryAndMenuRequests();
	void ApplyPanelRequests();
	bool IsSceneViewInputBlocked();
	void UpdateSceneCamera(float deltaTime, const ViewportInput &viewport);
	bool UpdatePreviewWithoutSceneTarget();
	bool UpdateSceneViewRenderer(const RenderTexture &target, bool afterFraming,
	    DirectX::XMFLOAT4X4 &view, DirectX::XMFLOAT4X4 &projection);
	bool ApplySceneFraming(const RenderTexture &target, const ViewportInput &viewport, bool inputBlocked,
	    DirectX::XMFLOAT4X4 &view, DirectX::XMFLOAT4X4 &projection);
	bool PlaceSceneViewDrop(const RenderTexture &target);
	bool BeginGizmoEdit(bool multipleSelection, SceneObjectId activeId, const Transform &beforeGizmo,
	    const Transform &beforeLocal);
	bool ApplySingleGizmoEdit(SceneObjectId activeId, SceneObject *selected, const Transform &singleGizmo);
	bool ApplyGizmoChange(const RenderTexture &target, bool multipleSelection, SceneObjectId activeId,
	    SceneObject *selected, const Transform &beforeGizmo, const Transform &beforeLocal,
	    const Transform &singleGizmo);
	Transform * ResolveGizmoTransform(bool multipleSelection, SceneObjectId activeId, const SceneObject *selected,
	    Transform &singleGizmo);
	bool DrawAndApplyGizmo(const RenderTexture &target, const ViewportInput &viewport, bool inputBlocked,
	    const DirectX::XMFLOAT4X4 &view, const DirectX::XMFLOAT4X4 &projection,
	    bool &blocksSelection);
	void UpdateSceneSelection(bool inputBlocked, bool blocksSelection, const DirectX::XMFLOAT4X4 &view,
	    const DirectX::XMFLOAT4X4 &projection);
	bool UpdateSceneDebugOverlays();
	bool DrawSceneView(float deltaTime);
	bool Run(float deltaTime);
};

bool EditorScene::EditingFrame::CanApplyPanelRequest() {
	return !editor.IsBusy() && action == EditorAction::NONE &&
	       hierarchyRequest.action == HierarchyPanel::Action::NONE;
}

void EditorScene::EditingFrame::DrawSceneCheck() {
	checkedRequest = editor.sceneCheckPanel_.Draw(
	    editor.ui_, scene, editor.cameraController_.GetPose(), editor.exportConfig_.actions,
	    history.GetCurrentStateId());
	hasCheckRequest =
	    checkedRequest.objectId != 0 || !checkedRequest.scenePath.empty() ||
	    !checkedRequest.reloadPath.empty();

	if (!wasBusy && checkedRequest.objectId != 0) {
		editor.FinishEdit();

		if (editor.selection_.SelectOnly(checkedRequest.objectId)) {
			editor.hierarchyPanel_.RequestReveal(editor.selection_.GetActiveId());
		}
	}
}

void EditorScene::EditingFrame::DrawInspector() {
	// ギズモ操作とInspectorの編集を、同じ履歴として混在させない
	editor.ui_.BeginDisabled(editor.gizmo_.IsUsing() || editor.gizmoEditActive_ ||
	                  editor.sceneViewPanel_.IsSelecting());
	editor.inspectorPanel_.Draw(
	    editor.ui_, scene, editor.selection_.GetActiveId(), editor.HasSingleSelection(), history,
	    editor.clipboard_.GetTransform() != nullptr, &editor.models_, &editor.assets_,
	    editor.exportConfig_.actions);
	prefabRequest = editor.inspectorPanel_.GetPrefabRequest();
	hasPrefabRequest =
	    prefabRequest.action != PrefabInspector::Action::NONE;
	hasObjectRequest =
	    objectRequest.action != InspectorPanel::ObjectAction::NONE;
	colliderFitRequest = editor.inspectorPanel_.GetColliderFitRequest();
	editor.ui_.EndDisabled();

	if (!wasBusy && !editor.inspectorPanel_.GetAssetRevealPath().empty()) {
		editor.assetsPanel_.RequestReveal(editor.inspectorPanel_.GetAssetRevealPath());
	}
	const auto &sceneLocation = editor.inspectorPanel_.GetSceneLocationRequest();
	if (!wasBusy && !sceneLocation.empty()) {
		std::string error;
		if (!ShellUtils::RevealLocationInExplorer(sceneLocation, error)) {
			editor.ShowError(std::move(error));
		}
	}
}

bool EditorScene::EditingFrame::DrawPanels() {
	editor.ui_.BeginDisabled(wasBusy);

	DrawSceneCheck();

	hierarchyRequest = editor.hierarchyPanel_.Draw(
	    editor.ui_, scene, editor.selection_);

	if (hierarchyRequest.selectionChanged) {
		editor.FinishEdit();
	}

	DrawInspector();

	requestedModelPath = editor.assetsPanel_.Draw(
	    editor.ui_, editor.assets_,
	    !editor.gizmo_.IsUsing() && !editor.gizmoEditActive_ &&
	        !editor.sceneViewPanel_.IsSelecting(),
	    editor.selection_.GetCount() == 1);
	if (!wasBusy && editor.assetsPanel_.DidRefresh()) {
		editor.sceneCheckPanel_.RequestRecheckIfOpen();
	}
	requestedPrefab = editor.assetsPanel_.GetPrefabAppendRequest();

	historyRequest =
	    editor.historyPanel_.Draw(editor.ui_, history,
	                       !wasBusy && !editor.gizmo_.IsUsing() && !editor.gizmoEditActive_ &&
	                           !editor.sceneViewPanel_.IsSelecting());

	const auto selectionCount = editor.selection_.GetCount();
	const auto toolbarMode = selectionCount == 0 ? TransformGizmo::SelectionMode::NONE
	                         : selectionCount > 1
	                             ? TransformGizmo::SelectionMode::MULTIPLE
	                             : TransformGizmo::SelectionMode::SINGLE;
	const bool sceneViewReady =
	    editor.sceneViewPanel_.DrawUI(editor.ui_, editor.gizmo_, toolbarMode, true);
	hasAssetDrop =
	    !modelDrop.path.empty() || !sceneDrop.path.empty();

	if (hierarchyRequest.windowFocused) {
		editor.hierarchySelectionScope_ = true;
	} else if (editor.sceneViewPanel_.GetInput().windowFocused) {
		editor.hierarchySelectionScope_ = false;
	}

	editor.ui_.EndDisabled();

	return sceneViewReady;
}

void EditorScene::EditingFrame::ApplyPrefabRequest() {
	if (!wasBusy && hasPrefabRequest && CanApplyPanelRequest()) {
		editor.FinishEdit();
		std::string error;
		bool success = true;

		switch (prefabRequest.action) {
		case PrefabInspector::Action::REFRESH:
		case PrefabInspector::Action::REVERT:
			success = PrefabInstances::Refresh(
			    history, prefabRequest.root, error,
			    prefabRequest.action == PrefabInspector::Action::REVERT);
			break;
		case PrefabInspector::Action::SAVE_ASSET:
			success = PrefabInstances::SaveToAsset(history, prefabRequest.root,
			                                       error);
			if (success) {
				editor.assets_.Refresh();
			}

			break;
		case PrefabInspector::Action::UNPACK:
			success =
			    PrefabInstances::Unpack(history, prefabRequest.root, error);
			break;
		case PrefabInspector::Action::SELECT_ROOT:
			editor.selection_.SelectOnly(prefabRequest.root);
			editor.hierarchyPanel_.RequestReveal(prefabRequest.root);
			break;
		case PrefabInspector::Action::REVEAL_ASSET:
			editor.assetsPanel_.RequestReveal(
			    scene.FindObject(prefabRequest.root)->prefabLink->asset);
			break;
		case PrefabInspector::Action::NONE:
			break;
		}

		if (!success) {
			editor.ShowError(error);
		}
	}
}

void EditorScene::EditingFrame::ApplyAssetRenameRequest() {
	const auto &rename = editor.assetsPanel_.GetRenameRequest();

	if (!rename.empty() && CanApplyPanelRequest()) {
		editor.FinishEdit();
		editor.pendingRenamePath_ = rename;
		editor.assetRenameName_ = PathUtils::ToUtf8(rename.filename());
		editor.assetRenameError_.clear();
		editor.assetRenameFailurePath_.clear();
		editor.stage_ = DialogStage::RENAME_ASSET;
	}
}

void EditorScene::EditingFrame::ApplyAssetCopyRequest(const AssetsPanel::MoveRequest &paste) {
	if (!paste.sources.empty() && CanApplyPanelRequest()) {
		std::string error;
		auto copies = AssetUsage::CopyTo(paste.sources, paste.directory,
		                                editor.assets_.GetRootDirectory(), editor.project_.GetRoot(), error);
		if (copies.empty()) {
			editor.ShowError(std::move(error));
		} else {
			editor.assets_.Refresh();
			editor.assetsPanel_.RequestSelectResults(std::move(copies));
		}
	}
}

void EditorScene::EditingFrame::ApplyAssetFileRequests() {
	const auto &paste = editor.assetsPanel_.GetPasteRequest();
	const bool cutPaste = !paste.sources.empty() && editor.assetsPanel_.IsCutPaste();
	const auto &move = cutPaste ? paste : editor.assetsPanel_.GetMoveRequest();

	if (!move.sources.empty() && CanApplyPanelRequest()) {
		AssetUsage::Moves moves;
		for (const auto &source : move.sources) {
			if (!PathUtils::IsSameFile(source.parent_path(), move.directory)) {
				moves.emplace_back(source, move.directory / source.filename());
			}
		}

		if (!moves.empty())
			editor.FinishEdit();

		std::string error;
		std::filesystem::path failurePath;
		bool nameConflict = false;
		if (!moves.empty() && !editor.RelocateAssets(moves, error, failurePath, &nameConflict)) {
			editor.ShowError(std::move(error));
			editor.failedAssetMoves_ = std::move(moves);
			editor.assetMoveFailurePath_ = std::move(failurePath);
			editor.assetMoveNameConflict_ = nameConflict;
			editor.failedAssetMoveWasCutPaste_ = cutPaste;
		} else if (cutPaste) {
			editor.assetsPanel_.FinishPaste();
		}
	}

	ApplyAssetRenameRequest();

	if (!cutPaste) {
		ApplyAssetCopyRequest(paste);
	}
}

void EditorScene::EditingFrame::ApplyAssetReferenceRequest() {
	const auto &recycle = editor.assetsPanel_.GetRecycleRequest();
	const auto &references = editor.assetsPanel_.GetReferenceRequest();

	if ((!recycle.empty() || !references.empty()) && CanApplyPanelRequest()) {
		editor.FinishEdit();
		const bool moveToRecycleBin = !recycle.empty();
		editor.pendingAssetPaths_ = moveToRecycleBin ? recycle : references;
		editor.assetReferenceFilter_.clear();
		editor.CheckAssetReferences(moveToRecycleBin);
		editor.stage_ = moveToRecycleBin ? DialogStage::RECYCLE_ASSET
		                          : DialogStage::ASSET_REFERENCES;
	}
}

void EditorScene::EditingFrame::ApplyPrefabAppendRequest() {
	if (!requestedPrefab.empty() && CanApplyPanelRequest()) {
		editor.AppendPrefab(requestedPrefab);
	}
}

void EditorScene::EditingFrame::ApplyOpenSceneRequest() {
	const bool openSceneFromCheck = !checkedRequest.scenePath.empty();
	const auto &requestedScene = openSceneFromCheck
	                                 ? checkedRequest.scenePath
	                                 : editor.assetsPanel_.GetSceneOpenRequest();
	if (!requestedScene.empty() && CanApplyPanelRequest()) {
		sceneOpenObject = openSceneFromCheck ? checkedRequest.destinationObjectId : 0;
		const bool sameScene =
		    !editor.document_.GetFilePath().empty() &&
		    PathUtils::IsSameFile(requestedScene, editor.document_.GetFilePath());
		if (!sameScene) {
			// 保存確認が終わるまで、表示中の選択が変わっても開く対象を保持する。
			editor.pendingOpenPath_ = requestedScene;
			action = openSceneFromCheck ? EditorAction::OPEN_SCENE_CHECK_REFERENCE
			                            : EditorAction::OPEN_PATH;
		} else if (sceneOpenObject != 0) {
			editor.FinishEdit();
			editor.RevealReferenceObject(sceneOpenObject);
		}
	}
}

void EditorScene::EditingFrame::ApplyScriptRequest() {
	const auto &inspectorScript = editor.inspectorPanel_.GetScriptEditRequest();
	const bool editScriptFromCheck = !checkedRequest.scriptPath.empty();
	const auto &scriptEdit = editScriptFromCheck ? checkedRequest.scriptPath
	                         : !consoleScript.path.empty() ? consoleScript.path
	                         : !inspectorScript.empty() ? inspectorScript
	                                                   : editor.assetsPanel_.GetScriptEditRequest();
	if ((editor.assetsPanel_.IsScriptCreateRequested() || !scriptEdit.empty()) &&
	    CanApplyPanelRequest()) {
		editor.FinishEdit();
		std::string error;
		const bool opened =
		    !scriptEdit.empty()
		        ? editor.scriptEditorDialog_.ShowEdit(
		              scriptEdit, error, editScriptFromCheck
		                                     ? checkedRequest.scriptDiagnostic
		                                     : consoleScript.diagnostic,
		              editScriptFromCheck ? std::filesystem::path{}
		                                  : consoleScript.diagnosticPath)
		        : editor.scriptEditorDialog_.ShowCreate(
		              editor.assets_.GetRootDirectory(),
		              editor.assetsPanel_.GetOpenDirectory(), error);
		if (opened) {
			editor.stage_ = editScriptFromCheck ? DialogStage::EDIT_SCENE_CHECK_SCRIPT
			                             : DialogStage::EDIT_SCRIPT;
		} else {
			editor.ShowError(error);
		}
	}
}

void EditorScene::EditingFrame::ApplyClipRequest() {
	const auto &clipEdit = editor.assetsPanel_.GetAnimationClipEditRequest();
	if ((editor.assetsPanel_.IsAnimationClipCreateRequested() || !clipEdit.empty()) &&
	    CanApplyPanelRequest()) {
		editor.FinishEdit();
		try {
			std::string error;
			if (clipEdit.empty()) {
				editor.animationClipEditor_.ShowCreate(AssetFolders::Resolve(
				    editor.assets_.GetRootDirectory(), editor.assetsPanel_.GetOpenDirectory()));
				editor.stage_ = DialogStage::EDIT_ANIMATION_CLIP;
			} else if (editor.animationClipEditor_.ShowEdit(clipEdit, editor.document_.GetScene(), error)) {
				editor.stage_ = DialogStage::EDIT_ANIMATION_CLIP;
			} else {
				editor.ShowError(std::move(error));
			}
		} catch (const std::exception &error) {
			editor.ShowError(error.what());
		}
	}
}

void EditorScene::EditingFrame::ApplyAssetCreationRequests() {
	if (editor.assetsPanel_.IsPrefabCreateRequested() &&
	    editor.selection_.GetCount() == 1 && CanApplyPanelRequest()) {
		editor.FinishEdit();
		std::string error;
		if (editor.prefabCreateDialog_.Show(
		        scene, editor.selection_.GetActiveId(), editor.assets_.GetRootDirectory(),
		        editor.assetsPanel_.GetOpenDirectory(), error)) {
			editor.stage_ = DialogStage::CREATE_PREFAB;
		} else {
			editor.ShowError(error);
		}
	}

	const auto import = editor.assetsPanel_.GetImportRequest();
	if (import &&
	    CanApplyPanelRequest()) {
		try {
			editor.FinishEdit();
			editor.assetImportDialog_.Show(editor.assets_, editor.assetsPanel_.GetOpenDirectory(), *import);
			editor.stage_ = DialogStage::IMPORT_ASSET;
		} catch (const std::exception &error) {
			Logger::Error(std::format("EditorScene::ImportAsset: {}", error.what()));
			editor.ShowError("Could not open asset import. See the log for details.");
		}
	}
}

void EditorScene::EditingFrame::ApplyHierarchyRequest() {
	if (hierarchyRequest.action != HierarchyPanel::Action::NONE) {
		// 編集中の内容を、物体を消す前に確定する
		editor.FinishEdit();

		try {
			switch (hierarchyRequest.action) {
			case HierarchyPanel::Action::REPARENT_OBJECTS:
				if (!editor.document_.GetHistory().SetParent(
				        hierarchyRequest.parentObjects,
				        hierarchyRequest.parentId,
				        hierarchyRequest.keepWorld)) {
					editor.ShowError("Could not change parent. A parent cannot be "
					          "one of its descendants. If the world "
					          "transform requires shear, hold Alt while "
					          "dropping to keep the local transform.");
				} else {
					editor.hierarchyPanel_.RequestReveal(editor.selection_.GetActiveId());
				}

				break;
			case HierarchyPanel::Action::CREATE_EMPTY:
				editor.CreateObject(SceneObject{});
				break;
			case HierarchyPanel::Action::DELETE_OBJECTS:
				editor.DeleteSelectedObjects();
				break;
			case HierarchyPanel::Action::COPY_OBJECTS:
				editor.CopySelectedObjects(false);
				break;
			case HierarchyPanel::Action::DUPLICATE_OBJECTS:
				editor.DuplicateSelectedObjects();
				break;
			case HierarchyPanel::Action::RENAME_OBJECT:
				if (editor.HasSingleSelection()) {
					editor.inspectorPanel_.RequestRename(editor.selection_.GetActiveId());
				}

				break;
			case HierarchyPanel::Action::FRAME_SELECTED:
				editor.frameRequest_ = FrameRequest::SELECTED;
				break;
			case HierarchyPanel::Action::HIDE_OBJECTS:
				editor.ChangeVisibility(editor.selection_.GetIds(), false);
				break;
			case HierarchyPanel::Action::SHOW_OBJECTS:
				editor.ChangeVisibility(editor.selection_.GetIds(), true);
				break;
			case HierarchyPanel::Action::NONE:
				break;
			}
		} catch (const std::exception &error) {
			Logger::Error(std::format(
			    "EditorScene: 物体の編集に失敗しました: {}", error.what()));

			editor.ShowError(
			    "Could not edit the object. See the log for details.");
		}
	}
}

void EditorScene::EditingFrame::ApplyObjectAndReloadRequests() {
	if (colliderFitRequest != 0 && CanApplyPanelRequest()) {
		editor.FitCollider(colliderFitRequest);
	}

	if (!checkedRequest.reloadPath.empty() && CanApplyPanelRequest()) {
		editor.ReloadAsset(checkedRequest.reloadPath);
	}

	if (!editor.IsBusy() && !requestedModelPath.empty()) {
		editor.PlaceModel(requestedModelPath);
	}

	if (modelRequest.objectId != 0 && CanApplyPanelRequest()) {
		editor.AssignModel(modelRequest.objectId, modelRequest.path);
	}

	if (visibilityRequest.objectId != 0 && CanApplyPanelRequest()) {
		editor.ChangeVisibility({&visibilityRequest.objectId, 1},
		                 visibilityRequest.visible);
	}

	if (!editor.IsBusy() && action == EditorAction::NONE && hasObjectRequest &&
	    hierarchyRequest.action == HierarchyPanel::Action::NONE) {
		editor.ApplyInspectorRequest(objectRequest);
	}
}

bool EditorScene::EditingFrame::CanReadHistoryOrShortcut() {
	return
	    action == EditorAction::NONE && colliderFitRequest == 0 &&
	    !hasAssetDrop && modelRequest.objectId == 0 &&
	    visibilityRequest.objectId == 0 && !hasObjectRequest &&
	    !hasCheckRequest && requestedPrefab.empty();
}

void EditorScene::EditingFrame::ApplyHistoryAndMenuRequests() {
	if (!editor.IsBusy()) {
		const bool canReadHistoryOrShortcut = CanReadHistoryOrShortcut();

		if (canReadHistoryOrShortcut && historyRequest &&
		    requestedModelPath.empty() &&
		    hierarchyRequest.action == HierarchyPanel::Action::NONE) {
			editor.RestoreHistory(*historyRequest);
		}

		if (canReadHistoryOrShortcut && !historyRequest) {
			const bool objectPanelFocused =
			    hierarchyRequest.windowFocused ||
			    editor.sceneViewPanel_.GetInput().windowFocused;

			action = editor.ReadShortcut(objectPanelFocused);
		}

		if (action != EditorAction::NONE) {
			editor.StartAction(action, action == EditorAction::OPEN_SCENE_CHECK_REFERENCE
			                        ? sceneOpenObject : 0);
		}
	}
}

void EditorScene::EditingFrame::ApplyPanelRequests() {
	if (wasBusy) {
		return;
	}
	ApplyAssetFileRequests();
	ApplyAssetReferenceRequest();
	ApplyPrefabAppendRequest();
	ApplyOpenSceneRequest();
	ApplyScriptRequest();
	ApplyClipRequest();
	ApplyAssetCreationRequests();
	ApplyHierarchyRequest();
	ApplyObjectAndReloadRequests();
	ApplyHistoryAndMenuRequests();
}

bool EditorScene::EditingFrame::IsSceneViewInputBlocked() {
	return
	    wasBusy || editor.IsBusy() || action != EditorAction::NONE ||
	    hasCheckRequest || hasPrefabRequest ||
	    !requestedModelPath.empty() ||
	    !requestedPrefab.empty() || hasAssetDrop ||
	    modelRequest.objectId != 0 || visibilityRequest.objectId != 0 ||
	    colliderFitRequest != 0 || hasObjectRequest ||
	    historyRequest.has_value() ||
	    hierarchyRequest.action != HierarchyPanel::Action::NONE;
}

void EditorScene::EditingFrame::UpdateSceneCamera(float deltaTime, const ViewportInput &viewport) {
	ViewportInput cameraInput = viewport;

	if (editor.gizmo_.IsUsing() || editor.sceneViewPanel_.IsSelecting()) {
		cameraInput = {};
	}

	Transform orbitTransform;
	const DirectX::XMFLOAT3 *orbitTarget = nullptr;

	if (cameraInput.leftPressed && editor.input_.GetKeyboard().IsDown(Key::ALT)) {
		if (editor.selection_.GetCount() == 1) {
			if (SceneHierarchy::GetWorldPosition(
			        scene, editor.selection_.GetActiveId(), orbitTransform.translation)) {
				orbitTarget = &orbitTransform.translation;
			}
		} else if (SelectionPivot::Make(scene, editor.selection_,
		                                SelectionPivot::Mode::CENTER,
		                                orbitTransform)) {
			orbitTarget = &orbitTransform.translation;
		}
	}

	editor.cameraController_.Update(editor.input_, cameraInput, deltaTime, orbitTarget);
}

bool EditorScene::EditingFrame::UpdatePreviewWithoutSceneTarget() {
	editor.sceneViewPanel_.CancelSelection();

	if (editor.gizmoEditActive_) {
		history.CommitEdit();
		editor.gizmoEditActive_ = false;
	}

	editor.gizmo_.Cancel();

	if (editor.windowFocusRequest_) {
		editor.ui_.FocusWindow(editor.windowFocusRequest_);
	}

	return editor.playMode_.UpdatePreview(scene, editor.cameraController_.GetPose());
}

bool EditorScene::EditingFrame::UpdateSceneViewRenderer(const RenderTexture &target, bool afterFraming,
	    DirectX::XMFLOAT4X4 &view, DirectX::XMFLOAT4X4 &projection) {
	if (!editor.renderer_.SetCameraPose(editor.cameraController_.GetPose())) {
		Logger::Error(afterFraming
		                  ? "EditorScene: 移動後のカメラの姿勢が無効です。"
		                  : "EditorScene: カメラの姿勢が無効です。");
		return false;
	}
	if (!editor.renderer_.SetCameraSettings(editor.sceneProjection_) ||
	    !editor.renderer_.SetFallbackAmbient(editor.exportConfig_.lighting.ambient) ||
	    !editor.renderer_.Update(target.GetWidth(), target.GetHeight())) {
		return false;
	}
	if (!editor.renderer_.GetCameraMatrices(view, projection)) {
		Logger::Error(afterFraming
		                  ? "EditorScene: 移動後のカメラ行列を取得できませんでした。"
		                  : "EditorScene: カメラ行列を取得できませんでした。");
		return false;
	}
	return true;
}

bool EditorScene::EditingFrame::ApplySceneFraming(const RenderTexture &target, const ViewportInput &viewport, bool inputBlocked,
	    DirectX::XMFLOAT4X4 &view, DirectX::XMFLOAT4X4 &projection) {
	FrameRequest frameRequest = editor.frameRequest_;
	editor.frameRequest_ = FrameRequest::NONE;

	if (!inputBlocked && frameRequest == FrameRequest::NONE) {
		frameRequest =
		    editor.ReadFrameShortcut(viewport, hierarchyRequest.windowFocused);
	}

	if (frameRequest != FrameRequest::NONE &&
	    editor.FrameObjects(frameRequest, projection)) {
		// 移動後のカメラを、ギズモや選択判定にも同じフレームで反映する
		if (!UpdateSceneViewRenderer(target, true, view, projection)) {
			return false;
		}
	}

	return true;
}

bool EditorScene::EditingFrame::PlaceSceneViewDrop(const RenderTexture &target) {
	if (!wasBusy && CanApplyPanelRequest() &&
	    hasAssetDrop) {
		Ray ray;
		const auto &drop = sceneDrop.path.empty() ? modelDrop : sceneDrop;

		if (!editor.renderer_.CreatePickingRay(drop.imagePosition.x,
		                                drop.imagePosition.y, ray)) {
			editor.ShowError("Could not determine the asset placement position.");
		} else {
			const bool placed = sceneDrop.path.empty()
			                        ? editor.PlaceModel(drop.path, &ray)
			                        : editor.PlaceDroppedObjects(drop.path, ray);
			if (placed &&
			    !editor.renderer_.Update(target.GetWidth(), target.GetHeight())) {
				return false;
			}
		}
	}

	return true;
}

bool EditorScene::EditingFrame::BeginGizmoEdit(bool multipleSelection, SceneObjectId activeId, const Transform &beforeGizmo,
	    const Transform &beforeLocal) {
	if (!editor.gizmoEditActive_) {
		if (multipleSelection) {
			// ギズモ用の値だけが変わった段階で、全物体の開始値を保持する
			if (!history.BeginTransforms(editor.selection_.GetIds())) {
				Logger::Error("EditorScene: "
				              "複数物体の編集履歴を開始できませんでした。");
				return false;
			}

			editor.selectionGizmoStart_ = beforeGizmo;
		} else if (!history.BeginTransform(activeId, beforeLocal)) {
			Logger::Error(
			    "EditorScene: ギズモの編集履歴を開始できませんでした。");
			return false;
		}

		editor.gizmoEditActive_ = true;
	}

	return true;
}

bool EditorScene::EditingFrame::ApplySingleGizmoEdit(SceneObjectId activeId, SceneObject *selected, const Transform &singleGizmo) {
	bool applied = true;
	switch (editor.gizmo_.GetOperation()) {
	case TransformGizmo::Operation::TRANSLATE:
		applied = SceneHierarchy::SetWorldPosition(
		    scene, activeId, singleGizmo.translation);
		break;
	case TransformGizmo::Operation::ROTATE:
		applied = SceneHierarchy::SetWorldPose(scene, activeId,
		                                       singleGizmo.translation,
		                                       singleGizmo.rotation);
		break;
	case TransformGizmo::Operation::SCALE:
		// 単体の拡縮は親のワールド拡縮ではなく、Inspectorと同じローカルの値を編集する。
		if (TransformUtils::IsValid(singleGizmo))
			selected->transform.scale = singleGizmo.scale;
		else
			applied = false;
		break;
	}

	if (!applied)
		editor.FinishEdit();
	return applied;
}

bool EditorScene::EditingFrame::ApplyGizmoChange(const RenderTexture &target, bool multipleSelection, SceneObjectId activeId,
	    SceneObject *selected, const Transform &beforeGizmo, const Transform &beforeLocal,
	    const Transform &singleGizmo) {
	if (!BeginGizmoEdit(multipleSelection, activeId, beforeGizmo, beforeLocal)) {
		return false;
	}

	bool applied = true;

	if (multipleSelection) {
		applied = history.UpdateTransforms(editor.selectionGizmoStart_,
		                                   editor.selectionGizmoTransform_);

		if (!applied) {
			// 無効な変形は反映せず、直前の有効な状態で編集を確定する
			editor.selectionGizmoTransform_ = beforeGizmo;
			editor.FinishEdit();
			Logger::Error("EditorScene: 複数物体の変形情報が無効です。");
		}
	}

	if (!multipleSelection) {
		applied = ApplySingleGizmoEdit(activeId, selected, singleGizmo);
	}

	if (applied &&
	    !editor.renderer_.Update(target.GetWidth(), target.GetHeight())) {
		return false;
	}
	return true;
}

Transform *EditorScene::EditingFrame::ResolveGizmoTransform(bool multipleSelection, SceneObjectId activeId, const SceneObject *selected,
	    Transform &singleGizmo) {
	Transform *transform = nullptr;

	if (multipleSelection) {
		if (editor.gizmoEditActive_ ||
		    editor.MakeSelectionTransform(editor.selectionGizmoTransform_)) {
			transform = &editor.selectionGizmoTransform_;
		}
	} else if (editor.HasSingleSelection() && selected) {
		SceneWorldTransform world;

		if (SceneHierarchy::GetWorldTransform(scene, activeId, world)) {
			singleGizmo = selected->transform;
			singleGizmo.translation = world.GetPosition();
			singleGizmo.rotation = world.rotation;
			transform = &singleGizmo;
		}
	}

	return transform;
}

bool EditorScene::EditingFrame::DrawAndApplyGizmo(const RenderTexture &target, const ViewportInput &viewport, bool inputBlocked,
	    const DirectX::XMFLOAT4X4 &view, const DirectX::XMFLOAT4X4 &projection,
	    bool &blocksSelection) {
	const SceneObjectId activeId = editor.selection_.GetActiveId();
	const bool multipleSelection = editor.selection_.GetCount() > 1;
	const auto selectionMode = multipleSelection
	                               ? TransformGizmo::SelectionMode::MULTIPLE
	                               : TransformGizmo::SelectionMode::SINGLE;

	SceneObject *selected = scene.FindObject(activeId);

	Transform singleGizmo;
	const Transform beforeLocal = selected ? selected->transform : Transform{};
	auto *transform = ResolveGizmoTransform(multipleSelection, activeId, selected, singleGizmo);

	const Transform beforeGizmo = transform ? *transform : Transform{};

	const bool gizmoEnabled =
	    !inputBlocked && transform != nullptr && viewport.applicationFocused &&
	    !viewport.rightDown && !viewport.middleDown && !ImGui::GetIO().KeyAlt &&
	    (!viewport.widgetActive || editor.gizmo_.IsUsing());

	const auto gizmoResult =
	    editor.sceneViewPanel_.DrawGizmo(editor.ui_, editor.gizmo_, view, projection, activeId,
	                              transform, gizmoEnabled, selectionMode);

	if (gizmoResult.changed &&
	    !ApplyGizmoChange(target, multipleSelection, activeId, selected, beforeGizmo, beforeLocal,
	                      singleGizmo)) {
		return false;
	}

	if (editor.gizmoEditActive_ && !editor.gizmo_.IsUsing()) {
		history.CommitEdit();
		editor.gizmoEditActive_ = false;
	}

	blocksSelection = gizmoResult.blocksSelection;
	return true;
}

void EditorScene::EditingFrame::UpdateSceneSelection(bool inputBlocked, bool blocksSelection, const DirectX::XMFLOAT4X4 &view,
	    const DirectX::XMFLOAT4X4 &projection) {
	const auto selectionRequest = editor.sceneViewPanel_.UpdateSelection(
	    editor.ui_, !inputBlocked, blocksSelection);

	try {
		if (editor.ApplySceneSelection(selectionRequest, view, projection)) {
			editor.FinishEdit();
		}
	} catch (const std::exception &error) {
		Logger::Error(std::format(
		    "EditorScene: 物体の選択に失敗しました: {}", error.what()));
		editor.ShowError("Could not select objects. See the log for details.");
	}
}

bool EditorScene::EditingFrame::UpdateSceneDebugOverlays() {
	// ギズモによる再更新とクリック選択が終わってから登録する
	if (editor.showGrid_ && !editor.sceneGrid_.Update(editor.renderer_, editor.cameraController_.GetPose().position,
	                                    editor.sceneProjection_.farClip)) {
		Logger::Error("EditorScene: グリッドを登録できませんでした。");
		return false;
	}

	if (editor.showSelectedColliders_ &&
	    !editor.colliderBounds_.Update(editor.renderer_, scene, editor.selection_.GetIds())) {
		Logger::Error("EditorScene: 衝突形状を表示できませんでした。");
		return false;
	}

	if (editor.showObjectMarkers_ &&
	    !editor.objectMarkers_.Update(editor.renderer_, scene, editor.selection_.GetIds())) {
		Logger::Error("EditorScene: 物体の目印を登録できませんでした。");
		return false;
	}

	for (const SceneObjectId id : editor.selection_.GetIds()) {
		if (!CameraFrustum::Update(editor.renderer_, scene, id, editor.exportConfig_.width,
		                           editor.exportConfig_.height)) {
			Logger::Error(
			    "EditorScene: カメラの撮影範囲を登録できませんでした。");
			return false;
		}

		if (!editor.selectionBounds_.Update(editor.renderer_, id)) {
			Logger::Error(
			    "EditorScene: 選択物体の外接ボックスを登録できませんでした。");
			return false;
		}
	}

	// 全ての線を登録した後、一度だけ頂点バッファへ転送する
	if (!editor.renderer_.UpdateDebugLines()) {
		Logger::Error("EditorScene: 線の頂点バッファを更新できませんでした。");
		return false;
	}

	return true;
}

bool EditorScene::EditingFrame::DrawSceneView(float deltaTime) {
	const bool inputBlocked = IsSceneViewInputBlocked();
	ViewportInput viewport = editor.sceneViewPanel_.GetInput();
	if (inputBlocked) {
		viewport = {};
	}
	UpdateSceneCamera(deltaTime, viewport);

	auto *target = editor.sceneViewPanel_.GetRenderTexture();
	if (!target) {
		return UpdatePreviewWithoutSceneTarget();
	}

	DirectX::XMFLOAT4X4 view;
	DirectX::XMFLOAT4X4 projection;
	if (!UpdateSceneViewRenderer(*target, false, view, projection) ||
	    !ApplySceneFraming(*target, viewport, inputBlocked, view, projection) ||
	    !PlaceSceneViewDrop(*target)) {
		return false;
	}

	bool blocksSelection = false;
	if (!DrawAndApplyGizmo(*target, viewport, inputBlocked, view, projection, blocksSelection)) {
		return false;
	}
	UpdateSceneSelection(inputBlocked, blocksSelection, view, projection);
	if (!UpdateSceneDebugOverlays()) {
		return false;
	}
	if (editor.windowFocusRequest_) {
		editor.ui_.FocusWindow(editor.windowFocusRequest_);
	}
	return editor.playMode_.UpdatePreview(scene, editor.cameraController_.GetPose());
}

bool EditorScene::EditingFrame::Run(float deltaTime) {
	if (!DrawPanels()) {
		return false;
	}
	editor.performancePanel_.Draw(editor.ui_);
	if (!editor.gizmoEditActive_ && !ImGui::IsAnyItemActive()) {
		history.CommitEdit();
	}
	ApplyPrefabRequest();
	ApplyPanelRequests();
	editor.UpdateDialogs();

	// 消えた物体だけを除き、残っている選択は維持する
	if (editor.selection_.RemoveMissing(scene)) {
		editor.FinishEdit();
	}
	return DrawSceneView(deltaTime);
}

bool EditorScene::Update(float deltaTime) {
	if (!std::isfinite(deltaTime) || deltaTime < 0.0f) {
		Logger::Error("EditorScene::Update: 経過時間が無効です。");
		return false;
	}

	UpdateRecovery(deltaTime);
	SynchronizePlayScene();

	playFrame_ = false;
	playSceneReady_ = false;

	if (!playMode_.IsPlaying() && playSelectionActive_) {
		ClearPlaySelection();
	}

	performancePanel_.Record(deltaTime);
	gizmo_.BeginFrame();

	windowFocusRequest_ = nullptr;
	EditorAction action = DrawMenuBar();
	dockLayout_.Draw(ui_, resetDockLayout_);
	resetDockLayout_ = false;

	if (exitQueued_ && playMode_.IsPlaying()) {
		playMode_.Stop();
	}

	ApplyPlayFrameAction(action, ReadPlayFrameAction(action));
	UpdatePlaySelectionState();
	if (playMode_.IsPlaying()) {
		return UpdatePlayingFrame(deltaTime, action);
	}

	if (exitQueued_ && stage_ == DialogStage::IDLE) {
		exitQueued_ = false;
		StartAction(EditorAction::EXIT);
	}

	DrawCameraSettings();
	DrawGridSettings();

	controlsPanel_.Draw();
	ConsolePanel::Request consoleScript;
	if (DrawEditingConsole(action, consoleScript)) {
		return true;
	}

	EditingFrame frame(*this, action, std::move(consoleScript));
	return frame.Run(deltaTime);
}

void EditorScene::Draw() const {
	playMode_.Draw();

	if (playFrame_) {
		if (auto *target = sceneViewPanel_.GetRenderTexture();
		    playSceneReady_ && target) {
			playSceneRenderer_.Draw(target);
		}

		return;
	}

	auto *target = sceneViewPanel_.GetRenderTexture();

	if (target) {
		renderer_.Draw(target);
	}
}

void EditorScene::Finalize() {
	FinishEdit();

	if (closeApproved_ || !document_.IsModified()) {
		ClearRecovery();
	} else {
		RecordRecovery();
	}

	recovery_.Release();

	if (canSavePreferences_) {
		auto current = preferences_;
		current.showGrid = showGrid_;
		current.showObjectMarkers = showObjectMarkers_;
		current.showSelectedColliders = showSelectedColliders_;
		current.operation = gizmo_.GetOperation();
		current.space = gizmo_.GetSpace();
		current.pivotMode = gizmo_.GetPivotMode();
		current.snapping = gizmo_.IsSnapping();
		current.snap = gizmo_.GetSnapSettings();
		current.camera = cameraController_.GetSettings();
		current.sceneProjection = sceneProjection_;
		current.grid = sceneGrid_.GetSettings();
		if (project_.GetRoot().empty()) {
			current.gameExport = exportConfig_;
			current.assets = assetSources_;
		} else {
			current.lastProject = project_.GetRoot();
			current.RememberProject(project_.GetRoot());
			if (failedRestoredScene_.empty()) {
				current.RememberProjectScene(project_.GetRoot(), document_.GetFilePath());
			}
			current.RememberProjectAssetFolder(project_.GetRoot(),
			                                  assetsPanel_.GetOpenDirectory());
		}
		current.RememberSceneView(document_.GetFilePath(), cameraController_.GetViewState());
		current.RememberSceneSelection(document_.GetFilePath(), selection_.GetIds());
		const auto recent = recentScenes_.GetPaths();
		current.recentScenes.assign(recent.begin(), recent.end());

		if (!(current == preferences_) && current.Save()) {
			preferences_ = current;
		}
	}

	performancePanel_.Reset();
	playStatePanel_.Reset();
	playSceneReady_ = false;
	ClearPlaySelection();
	playSceneRenderer_.Finalize();
	playMode_.Finalize();
	sceneViewPanel_.Finalize();
	renderer_.Finalize();

	document_.New();
	sceneCheckPanel_.Reset();
	frameRequest_ = FrameRequest::NONE;
	selection_.Clear();

	hierarchyPanel_.Clear();
	pendingPlayCamera_ = 0;
	inspectorPanel_.Clear();

	stage_ = DialogStage::IDLE;
	pendingAction_ = EditorAction::NONE;
	exitQueued_ = false;
	closeApproved_ = false;
	errorOpenRequested_ = false;
	errorMessage_.clear();
	errorScriptPath_.clear();
	errorActionMessage_.clear();
	errorObjectId_ = 0;

	assetsPanel_.Clear();
	assets_.Clear();
	clipboard_.Clear();

	cameraController_.Reset();
}

bool EditorScene::RequestClose() {
	// ほかのダイアログ中の終了要求は、操作完了まで保持する
	if (!closeApproved_ && pendingAction_ != EditorAction::EXIT) {
		exitQueued_ = true;
	}

	return false;
}

bool EditorScene::IsCloseApproved() const {
	return closeApproved_;
}

std::string EditorScene::GetWindowTitle() const {
	std::string name;
	if (recoverySourceFile_) {
		name = recoverySourceFile_->empty()
		           ? "Recovered Scene"
		           : "Recovered: " + PathUtils::ToUtf8(recoverySourceFile_->filename());
	} else {
		name = document_.GetFilePath().empty()
		           ? "Untitled"
		           : PathUtils::ToUtf8(document_.GetFilePath().filename());
	}

	if (!project_.GetRoot().empty()) {
		return std::format("{}{} - {} - Editor", name,
		                   document_.IsModified() ? "*" : "",
		                   project_.GetGameConfig().title);
	}

	return std::format("{}{} - Editor", name,
	                   document_.IsModified() ? "*" : "");
}

void EditorScene::DrawRecentProjectsMenu(bool enabled, EditorAction &action) {
	const auto &recentProjects = preferences_.recentProjects;
	const auto &activeRoot = project_.GetRoot();
	const auto isActiveProject = [&](const auto &root) {
		return !activeRoot.empty() && PathUtils::IsSameFile(activeRoot, root);
	};
	if (!recentProjects.empty() &&
	    (recentProjects.size() > 1 || !isActiveProject(recentProjects.front())) &&
	    ImGui::BeginMenu("Recent Projects", enabled)) {
		std::size_t index = 0;
		for (const auto &root : recentProjects) {
			if (isActiveProject(root))
				continue;

			const auto label = std::format("{}###RecentProject{}",
			                               RecentPathName(root, recentProjects), index++);
			if (ui_.MenuItem(label.c_str(), nullptr, enabled)) {
				pendingOpenPath_ = root;
				action = EditorAction::OPEN_PROJECT_PATH;
			}
			ImGui::SetItemTooltip("%s", PathUtils::ToUtf8(root).c_str());
		}
		ui_.EndMenu();
	}
}

void EditorScene::DrawStartupSceneMenu(
    bool enabled, bool hasProject, const std::filesystem::path &startup, EditorAction &action) {
	if (hasProject && ImGui::BeginMenu("Startup Scene", enabled)) {
		if (ui_.MenuItem("Choose Startup Scene...")) {
			action = EditorAction::BROWSE_STARTUP_SCENE;
		}
		if (!startup.empty()) {
			ImGui::SetItemTooltip("%s", PathUtils::ToUtf8(startup).c_str());
			if (ui_.MenuItem("Clear Startup Scene")) {
				action = EditorAction::CLEAR_STARTUP_SCENE;
			}
			ImGui::SetItemTooltip("Play and export will use the scene you are editing.");
		}
		ImGui::EndMenu();
	}
}

void EditorScene::DrawRecentScenesMenu(
    bool enabled, const std::filesystem::path &current, EditorAction &action) {
	const auto recent = recentScenes_.GetPaths();
	auto reopenable = recent | std::views::filter([&](const auto &path) {
		return current.empty() || !PathUtils::IsSameFile(path, current);
	});
	if (!reopenable.empty() && ImGui::BeginMenu("Open Recent", enabled)) {
		std::size_t index = 0;
		for (const auto &path : reopenable) {
			const auto label = std::format("{}###RecentScene{}",
			                               RecentPathName(path, recent), index++);

			if (ui_.MenuItem(label.c_str(), nullptr, enabled)) {
				// 保存確認中に一覧が更新されても、開くパスは変えない
				pendingOpenPath_ = path;
				action = EditorAction::OPEN_PATH;
			}

			ImGui::SetItemTooltip("%s", PathUtils::ToUtf8(path).c_str());
		}

		ui_.EndMenu();
	}
}

void EditorScene::DrawFileSaveAndSettingsItems(
    bool enabled, bool hasProject, const std::filesystem::path &current, EditorAction &action) {
	if (ui_.MenuItem("Save", "Ctrl+S", enabled)) {
		action = EditorAction::SAVE;
	}

	if (ui_.MenuItem("Save As...", "Ctrl+Shift+S", enabled)) {
		action = EditorAction::SAVE_AS;
	}

	if (ui_.MenuItem("Recover Scene...", nullptr, enabled)) {
		action = EditorAction::RECOVER_SCENE;
	}

	if (!hasProject && ui_.MenuItem("Assets Folder...", nullptr, enabled)) {
		action = EditorAction::ASSETS_FOLDER;
	}

	if (ui_.MenuItem("Scene Settings...", nullptr, enabled)) {
		action = EditorAction::SCENE_SETTINGS;
	}

	if (ui_.MenuItem("Game Settings...", nullptr, enabled)) {
		action = EditorAction::GAME_SETTINGS;
	}

	if (ui_.MenuItem("Export Game...", nullptr, enabled)) {
		action = EditorAction::EXPORT_GAME;
	}

	if (ui_.MenuItem("Open Existing Game Export...", nullptr, enabled)) {
		action = EditorAction::OPEN_GAME_EXPORT;
	}

	if (!current.empty() && ui_.MenuItem("Reload Scene...", nullptr, enabled)) {
		action = EditorAction::RELOAD_SCENE;
	}
}

void EditorScene::DrawEditSelectionItems(bool enabled, EditorAction &action) {
	const bool hasSelection = HasSelection();
	const bool objectEnabled =
	    enabled && !ImGui::IsMouseDown(ImGuiMouseButton_Right) &&
	    !ImGui::IsMouseDown(ImGuiMouseButton_Middle);

	if (ui_.MenuItem("Select All", "Ctrl+A", enabled)) {
		action = EditorAction::SELECT_ALL;
	}

	const bool hasCopiedObjects = clipboard_.HasObjects();
	if (hasSelection || hasCopiedObjects)
		ui_.Separator();

	if (hasSelection && ui_.MenuItem("Copy", "Ctrl+C", objectEnabled)) {
		action = EditorAction::COPY_OBJECTS;
	}

	if (hasSelection && ui_.MenuItem("Cut", "Ctrl+X", objectEnabled)) {
		action = EditorAction::CUT_OBJECTS;
	}

	if (hasCopiedObjects && ui_.MenuItem("Paste", "Ctrl+V", enabled)) {
		action = EditorAction::PASTE_OBJECTS;
	}
}

void EditorScene::DrawSceneCameraMenu(bool enabled, EditorAction &action) {
	if (!playMode_.IsPlaying()) {
		if (ImGui::BeginMenu("Camera View", enabled)) {
			if (ui_.MenuItem("Front (-Z)")) {
				action = EditorAction::VIEW_FRONT;
			}

			if (ui_.MenuItem("Back (+Z)")) {
				action = EditorAction::VIEW_BACK;
			}

			if (ui_.MenuItem("Left (-X)")) {
				action = EditorAction::VIEW_LEFT;
			}

			if (ui_.MenuItem("Right (+X)")) {
				action = EditorAction::VIEW_RIGHT;
			}

			if (ui_.MenuItem("Top (+Y)")) {
				action = EditorAction::VIEW_TOP;
			}

			if (ui_.MenuItem("Bottom (-Y)")) {
				action = EditorAction::VIEW_BOTTOM;
			}

			ui_.EndMenu();
		}

		if (ui_.MenuItem("Camera Settings...", nullptr, enabled)) {
			cameraSettingsRequested_ = true;
		}
	}
}

void EditorScene::DrawViewPanelItems() {
	if (ui_.MenuItem("Reset Layout", nullptr, !IsBusy())) {
		resetDockLayout_ = true;
	}

	if (ui_.MenuItem("History...", nullptr, !IsBusy())) {
		historyPanel_.Show();
		windowFocusRequest_ = "History";
	}

	if (ui_.MenuItem("Console...", nullptr, !IsBusy())) {
		consolePanel_.Show();
		windowFocusRequest_ = "Console";
	}

	if (ui_.MenuItem("Scene Check...", nullptr,
	                 !IsBusy() && !playMode_.IsPlaying())) {
		sceneCheckPanel_.Show();
	}

	if (ui_.MenuItem("Performance...", nullptr, !IsBusy())) {
		performancePanel_.Show();
		windowFocusRequest_ = "Performance";
	}

	if (playMode_.IsPlaying() &&
	    ui_.MenuItem("Play State...", nullptr,
	                 stage_ == DialogStage::IDLE && !exitQueued_)) {
		playStatePanel_.Show();
		windowFocusRequest_ = "Play State";
	}
}

void EditorScene::DrawFileMenu(EditorAction &action) {
	if (ui_.BeginMenu("File")) {
		const bool enabled = !IsBusy();

		if (ui_.MenuItem("New Project...", nullptr, enabled)) {
			action = EditorAction::NEW_PROJECT;
		}

		if (ui_.MenuItem("Open Project...", nullptr, enabled)) {
			action = EditorAction::OPEN_PROJECT;
		}

		DrawRecentProjectsMenu(enabled, action);

		const auto startup = project_.GetStartupScene();
		const auto &current = document_.GetFilePath();

		const bool hasProject = !project_.GetRoot().empty();
		DrawStartupSceneMenu(enabled, hasProject, startup, action);

		ui_.Separator();

		if (ui_.MenuItem("New", "Ctrl+N", enabled)) {
			action = EditorAction::NEW;
		}

		if (ui_.MenuItem("Open...", "Ctrl+O", enabled)) {
			action = EditorAction::OPEN;
		}

		if (ui_.MenuItem("Import Game Scene...", nullptr, enabled)) {
			action = EditorAction::IMPORT_SCENE;
		}

		DrawRecentScenesMenu(enabled, current, action);

		ui_.Separator();

		DrawFileSaveAndSettingsItems(enabled, hasProject, current, action);

		ui_.EndMenu();
	}
}

void EditorScene::DrawEditMenu(EditorAction &action) {
	if (ui_.BeginMenu("Edit")) {
		const EditorHistory &history = document_.GetHistory();

		const bool enabled = !IsBusy() && !history.IsEditing() &&
		                     !gizmo_.IsUsing() &&
		                     !sceneViewPanel_.IsSelecting();

		const auto undo = history.GetUndoDescription();
		const auto redo = history.GetRedoDescription();
		const auto undoLabel = undo.empty()
		                           ? std::string("Undo###Undo")
		                           : std::format("Undo {}###Undo", undo);
		const auto redoLabel = redo.empty()
		                           ? std::string("Redo###Redo")
		                           : std::format("Redo {}###Redo", redo);

		if (ui_.MenuItem(undoLabel.c_str(), "Ctrl+Z",
		                 enabled && history.CanUndo())) {
			action = EditorAction::UNDO;
		}

		if (ui_.MenuItem(redoLabel.c_str(), "Ctrl+Y",
		                 enabled && history.CanRedo())) {
			action = EditorAction::REDO;
		}

		ui_.Separator();

		DrawEditSelectionItems(enabled, action);

		ui_.EndMenu();
	}
}

void EditorScene::DrawCreateMenu(EditorAction &action) {
	if (ui_.BeginMenu("Create")) {
		const bool enabled = !IsBusy() && !document_.GetHistory().IsEditing() &&
		                     !gizmo_.IsUsing() &&
		                     !sceneViewPanel_.IsSelecting();

		if (ui_.MenuItem("Box", nullptr, enabled)) {
			action = EditorAction::CREATE_BOX;
		}

		if (ImGui::BeginMenu("UI", enabled)) {
			if (ui_.MenuItem("Canvas"))
				action = EditorAction::CREATE_CANVAS;
			if (ui_.MenuItem("Text"))
				action = EditorAction::CREATE_UI_TEXT;
			if (ui_.MenuItem("Button"))
				action = EditorAction::CREATE_UI_BUTTON;
			if (ui_.MenuItem("Image"))
				action = EditorAction::CREATE_UI_IMAGE;
			ui_.EndMenu();
		}

		if (ui_.MenuItem("Camera from Scene View", nullptr, enabled)) {
			action = EditorAction::CREATE_CAMERA;
		}

		ui_.EndMenu();
	}
}

void EditorScene::DrawViewMenu(EditorAction &action) {
	if (ui_.BeginMenu("View")) {
		const bool enabled = !IsBusy() && !document_.GetHistory().IsEditing() &&
		                     !gizmo_.IsUsing() &&
		                     !sceneViewPanel_.IsSelecting();

		const bool hasFrameSelection = playMode_.IsPlaying()
		                                   ? playSelection_.GetCount() > 0
		                                   : HasSelection();
		if (hasFrameSelection && ui_.MenuItem("Frame Selected", "F", enabled)) {
			action = EditorAction::FRAME_SELECTED;
			ShowSceneView();
		}

		if (ui_.MenuItem("Frame All", "Shift+F", enabled)) {
			action = EditorAction::FRAME_ALL;
			ShowSceneView();
		}

		DrawSceneCameraMenu(enabled, action);

		ui_.Separator();
		ImGui::MenuItem("Grid", nullptr, &showGrid_, !IsBusy());

		if (ui_.MenuItem("Grid Settings...", nullptr, !IsBusy())) {
			gridSettingsRequested_ = true;
		}

		ImGui::MenuItem("Object Markers", nullptr, &showObjectMarkers_,
		                !IsBusy());

		ImGui::MenuItem("Selected Colliders", nullptr, &showSelectedColliders_,
		                !IsBusy());

		ui_.Separator();

		DrawViewPanelItems();

		ui_.EndMenu();
	}
}

EditorScene::EditorAction EditorScene::DrawMenuBar() {
	EditorAction action = EditorAction::NONE;

	if (!ui_.BeginMainMenuBar()) {
		return action;
	}

	ui_.BeginDisabled(playMode_.IsPlaying());

	DrawFileMenu(action);
	DrawEditMenu(action);
	DrawCreateMenu(action);
	ui_.EndDisabled();

	DrawViewMenu(action);

	if (ui_.BeginMenu("Help")) {
		if (ui_.MenuItem("Controls...", nullptr, !IsBusy())) {
			controlsPanel_.Show();
			windowFocusRequest_ = "Editor Controls";
		}

		ui_.EndMenu();
	}

	ui_.EndMainMenuBar();
	return action;
}

void EditorScene::DrawGridSettings() {
	if (gridSettingsRequested_) {
		ImGui::OpenPopup("EditorGridSettings");
		gridSettingsRequested_ = false;
	}

	if (!ImGui::BeginPopup("EditorGridSettings")) {
		return;
	}

	ImGui::BeginDisabled(IsBusy() || gizmo_.IsUsing() ||
	                     sceneViewPanel_.IsSelecting());
	auto settings = sceneGrid_.GetSettings();
	bool changed = ImGui::DragFloat("Spacing", &settings.spacing, 0.01f, 0.001f,
	                                SceneGrid::kMaximumSpacing, "%.3f");
	ImGui::SetItemTooltip("Distance between grid lines.");
	changed |= ImGui::DragFloat(
	    "Height", &settings.height, 0.01f, -SceneGrid::kMaximumHeight,
	    SceneGrid::kMaximumHeight, "%.3f", ImGuiSliderFlags_AlwaysClamp);

	if (changed) {
		sceneGrid_.SetSettings(settings);
	}

	ImGui::EndDisabled();
	ImGui::EndPopup();
}

void EditorScene::DrawCameraSettings() {
	if (cameraSettingsRequested_) {
		ImGui::OpenPopup("EditorCameraSettings");
		cameraSettingsRequested_ = false;
	}

	if (!ImGui::BeginPopup("EditorCameraSettings")) {
		return;
	}

	ImGui::BeginDisabled(gizmo_.IsUsing() || sceneViewPanel_.IsSelecting() ||
	                     ImGui::IsMouseDown(ImGuiMouseButton_Right) ||
	                     ImGui::IsMouseDown(ImGuiMouseButton_Middle));
	auto settings = cameraController_.GetSettings();
	bool changed = ImGui::DragFloat("Move speed", &settings.moveSpeed, 0.1f,
	                                0.01f, 10000.0f, "%.2f");
	changed |= ImGui::DragFloat("Mouse sensitivity", &settings.mouseSensitivity,
	                            0.0001f, 0.00001f, 1.0f, "%.5f");
	changed |= ImGui::DragFloat("Wheel distance", &settings.wheelDistance,
	                            0.01f, 0.01f, 10000.0f);
	ImGui::SetItemTooltip("Distance per wheel step. Scroll over the Scene to "
	                      "move forward or backward.");
	changed |= ImGui::DragFloat("Pan sensitivity", &settings.panSensitivity,
	                            0.0001f, 0.00001f, 100.0f, "%.5f");
	ImGui::SetItemTooltip("Middle-drag the Scene to pan the camera.");

	if (changed) {
		cameraController_.SetSettings(settings);
	}

	ImGui::SeparatorText("Scene Projection");
	auto projection = sceneProjection_;
	bool projectionChanged = ImGui::DragFloat(
	    "Scene Vertical FOV", &projection.verticalFovDegrees, 0.1f, 1.0f,
	    179.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	projectionChanged |=
	    ImGui::DragFloat("Scene Near Clip", &projection.nearClip, 0.01f, 0.001f,
	                     99999.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
	projectionChanged |=
	    ImGui::DragFloat("Scene Far Clip", &projection.farClip, 1.0f, 0.002f,
	                     100000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);

	if (projectionChanged && projection.IsValid()) {
		sceneProjection_ = projection;
	}

	ImGui::EndDisabled();
	ImGui::EndPopup();
}

bool EditorScene::ShortcutInputBlocked() const {
	// 文字入力中の操作は、ImGuiの入力欄へ任せる
	return IsBusy() || ImGui::GetIO().AppFocusLost || ui_.IsTextInputActive() ||
	    gizmo_.IsUsing() || sceneViewPanel_.IsSelecting() ||
	    document_.GetHistory().IsEditing();
}

EditorScene::EditorAction EditorScene::ReadPlainObjectShortcut(const Keyboard &keyboard,
                                                               bool objectEnabled) const {
	if (objectEnabled) {
		if (HasSingleSelection() && keyboard.IsPressed(Key::F2)) {
			return EditorAction::RENAME_OBJECT;
		}

		if (keyboard.IsPressed(Key::W)) {
			return EditorAction::GIZMO_MOVE;
		}

		if (keyboard.IsPressed(Key::E)) {
			return EditorAction::GIZMO_ROTATE;
		}

		if (keyboard.IsPressed(Key::R)) {
			return EditorAction::GIZMO_SCALE;
		}

		if (HasSingleSelection() &&
		    gizmo_.GetOperation() != TransformGizmo::Operation::SCALE &&
		    keyboard.IsPressed(Key::X)) {
			return EditorAction::GIZMO_SPACE;
		}
	}

	if (keyboard.IsPressed(Key::ESCAPE)) {
		return EditorAction::DESELECT_ALL;
	}

	if (objectEnabled &&
	    keyboard.IsPressed(Key::DELETE_KEY)) {
		return EditorAction::DELETE_OBJECTS;
	}
	return EditorAction::NONE;
}

EditorScene::EditorAction EditorScene::ReadObjectControlShortcut(const Keyboard &keyboard,
                                                                 bool objectEnabled) const {
	if (keyboard.IsPressed(Key::A)) {
		return EditorAction::SELECT_ALL;
	}

	if (objectEnabled && keyboard.IsPressed(Key::C)) {
		return EditorAction::COPY_OBJECTS;
	}

	if (objectEnabled && keyboard.IsPressed(Key::X)) {
		return EditorAction::CUT_OBJECTS;
	}

	if (clipboard_.HasObjects() && keyboard.IsPressed(Key::V)) {
		return EditorAction::PASTE_OBJECTS;
	}

	if (objectEnabled && keyboard.IsPressed(Key::D))
		return EditorAction::DUPLICATE_OBJECTS;
	return EditorAction::NONE;
}

EditorScene::EditorAction EditorScene::ReadGlobalControlShortcut(const Keyboard &keyboard,
                                                                 bool shift) {
	if (keyboard.IsPressed(Key::Z)) {
		return shift ? EditorAction::REDO : EditorAction::UNDO;
	}

	if (keyboard.IsPressed(Key::Y)) {
		return EditorAction::REDO;
	}

	if (keyboard.IsPressed(Key::S)) {
		return shift ? EditorAction::SAVE_AS : EditorAction::SAVE;
	}

	if (!shift && keyboard.IsPressed(Key::O)) {
		return EditorAction::OPEN;
	}

	if (keyboard.IsPressed(Key::N)) {
		return EditorAction::NEW;
	}

	return EditorAction::NONE;
}

EditorScene::EditorAction
EditorScene::ReadShortcut(bool objectPanelFocused) const {
	if (ShortcutInputBlocked())
		return EditorAction::NONE;

	const Keyboard &keyboard = input_.GetKeyboard();
	const bool control = keyboard.IsDown(Key::CTRL);
	const bool shift = keyboard.IsDown(Key::SHIFT);
	const bool alt = keyboard.IsDown(Key::ALT);
	const bool selectionEnabled = objectPanelFocused &&
	                              !ImGui::IsAnyItemActive() &&
	                              !ImGui::IsMouseDown(ImGuiMouseButton_Right) &&
	                              !ImGui::IsMouseDown(ImGuiMouseButton_Middle);
	const bool objectEnabled = selectionEnabled && HasSelection();

	if (selectionEnabled && !shift && !alt) {
		const auto action = control ? ReadObjectControlShortcut(keyboard, objectEnabled)
		                            : ReadPlainObjectShortcut(keyboard, objectEnabled);
		if (action != EditorAction::NONE)
			return action;
	}

	return control ? ReadGlobalControlShortcut(keyboard, shift) : EditorAction::NONE;
}

bool EditorScene::RequiresIdleEditor(EditorAction action) {
	return action == EditorAction::IMPORT_SCENE ||
	       action == EditorAction::ASSETS_FOLDER ||
	       action == EditorAction::OPEN_PATH ||
	       action == EditorAction::OPEN_SCENE_CHECK_REFERENCE ||
	       action == EditorAction::BROWSE_LAST_EDITED_SCENE ||
	       action == EditorAction::OPEN_EXPORT_ISSUE ||
	       action == EditorAction::OPEN_EXPORTED_SOURCE_SCENE ||
	       action == EditorAction::OPEN_PROJECT_PATH ||
	       action == EditorAction::OPEN_RECOVERY_PROJECT ||
	       action == EditorAction::RECOVER_SCENE ||
	       action == EditorAction::RESTORE_RECOVERY;
}

bool EditorScene::TryStartProjectAction(EditorAction action) {
	switch (action) {
	case EditorAction::CLEAR_STARTUP_SCENE: {
		const auto previous = project_.GetStartupScene();
		std::string error;
		if (!project_.Save(project_.GetGameConfig(), {}, error)) {
			ShowError(std::move(error));
		} else if (!previous.empty()) {
			exportDialog_.FollowStartupScene(project_.GetRoot(), previous,
			                                 document_.GetFilePath());
			SaveEditorSession();
		}
		return true;
	}
	case EditorAction::BROWSE_STARTUP_SCENE:
		BrowseStartupScene();
		stage_ = DialogStage::SELECT_STARTUP_SCENE;
		return true;

	case EditorAction::RECOVER_SCENE:
		ShowRecovery();
		return true;

	case EditorAction::ASSETS_FOLDER:
		try {
			fileDialog_.Show(FileDialogMode::SELECT_DIRECTORY,
			                 assets_.GetRootDirectory(), FileDialogFilter::SCENE,
			                 "Choose Assets Folder###FileDialog");
			stage_ = DialogStage::SELECT_ASSET_FOLDER;
		} catch (const std::exception &error) {
			Logger::Error(
			    std::format("EditorScene::AssetsFolder: {}", error.what()));
			ShowError(
			    "Could not select an Assets folder. See the log for details.");
		}

		return true;
	case EditorAction::NEW_PROJECT:
	case EditorAction::OPEN_PROJECT: {
		const auto directory = project_.GetRoot().empty()
		                           ? document_.GetFilePath().parent_path()
		                           : project_.GetRoot();
		const bool creating = action == EditorAction::NEW_PROJECT;
		projectDialog_.Show(FileDialogMode::SELECT_DIRECTORY, directory,
		                 creating ? FileDialogFilter::SCENE : FileDialogFilter::PROJECT,
		                 creating ? "New Project###FileDialog" : "Open Project###FileDialog");
		stage_ = creating
		             ? DialogStage::CREATE_PROJECT
		             : DialogStage::OPEN_PROJECT;
		return true;
	}
	default:
		return false;
	}
}

bool EditorScene::TryStartSettingsOrExportAction(EditorAction action) {
	switch (action) {
	case EditorAction::SCENE_SETTINGS: {
		FinishEdit();
		const auto &lighting = document_.GetScene().GetLighting();
		sceneAmbientOverride_ = lighting.has_value();
		sceneAmbientDraft_ = lighting ? lighting->ambient : exportConfig_.lighting.ambient;
		sceneSettingsOpenRequested_ = true;
		stage_ = DialogStage::SCENE_SETTINGS;
		return true;
	}

	case EditorAction::GAME_SETTINGS:
		gameSettingsDialog_.Show(exportConfig_,
		                         assets_.GetRootDirectory() /
		                             assetsPanel_.GetOpenDirectory());
		stage_ = DialogStage::GAME_SETTINGS;
		return true;
	case EditorAction::EXPORT_GAME:
		pendingAction_ = action;
		ExecutePendingAction();
		return true;
	case EditorAction::WRITE_GAME_EXPORT:
		pendingAction_ = action;
		ConfirmSceneChanges();
		return true;

	case EditorAction::OPEN_GAME_EXPORT: {
		auto directory = FindExistingDirectory(
		    preferences_.LastOpenedGameExport(project_.GetRoot()));
		if (directory.empty())
			directory = project_.GetRoot();
		fileDialog_.Show(FileDialogMode::SELECT_DIRECTORY, directory,
		                 FileDialogFilter::GAME_EXPORT,
		                 "Open Game Export###FileDialog");
		stage_ = DialogStage::SELECT_GAME_EXPORT;
		return true;
	}
	default:
		return false;
	}
}

bool EditorScene::TryStartViewAction(EditorAction action) {
	switch (action) {
	case EditorAction::VIEW_FRONT:
		SetCameraView(CameraView::FRONT);
		return true;
	case EditorAction::VIEW_BACK:
		SetCameraView(CameraView::BACK);
		return true;
	case EditorAction::VIEW_LEFT:
		SetCameraView(CameraView::LEFT);
		return true;
	case EditorAction::VIEW_RIGHT:
		SetCameraView(CameraView::RIGHT);
		return true;
	case EditorAction::VIEW_TOP:
		SetCameraView(CameraView::TOP);
		return true;
	case EditorAction::VIEW_BOTTOM:
		SetCameraView(CameraView::BOTTOM);
		return true;
	case EditorAction::GIZMO_MOVE:
		gizmo_.SetOperation(TransformGizmo::Operation::TRANSLATE);
		return true;
	case EditorAction::GIZMO_ROTATE:
		gizmo_.SetOperation(TransformGizmo::Operation::ROTATE);
		return true;
	case EditorAction::GIZMO_SCALE:
		gizmo_.SetOperation(TransformGizmo::Operation::SCALE);
		return true;
	case EditorAction::GIZMO_SPACE:
		gizmo_.ToggleSpace();
		return true;
	case EditorAction::FRAME_SELECTED:
		frameRequest_ = FrameRequest::SELECTED;
		return true;
	case EditorAction::FRAME_ALL:
		frameRequest_ = FrameRequest::ALL;
		return true;
	default:
		return false;
	}
}

void EditorScene::SelectAllObjects() {
	if (hierarchySelectionScope_) {
		hierarchyPanel_.SelectAllVisible(document_.GetScene(), selection_);
	} else {
		std::vector<SceneObjectId> ids;

		for (const auto &[id, object] : document_.GetScene().GetObjects()) {
			if (object.IsRenderable()) {
				ids.push_back(id);
			}
		}

		selection_.Set(std::move(ids));
	}
}

bool EditorScene::TryStartObjectEditAction(EditorAction action) {
	switch (action) {
	case EditorAction::RENAME_OBJECT:
		if (HasSingleSelection()) {
			inspectorPanel_.RequestRename(selection_.GetActiveId());
		}

		return true;
	case EditorAction::COPY_OBJECTS:
		CopySelectedObjects(false);
		return true;
	case EditorAction::CUT_OBJECTS:
		CopySelectedObjects(true);
		return true;
	case EditorAction::PASTE_OBJECTS:
		PasteObjects();
		return true;
	case EditorAction::SELECT_ALL:
		SelectAllObjects();
		return true;
	case EditorAction::DESELECT_ALL:
		selection_.Clear();
		return true;
	case EditorAction::UNDO:
		if (document_.GetHistory().CanUndo() &&
		    !document_.GetHistory().Undo()) {
			ShowError("Could not undo the edit.");
		}

		return true;

	case EditorAction::REDO:
		if (document_.GetHistory().CanRedo() &&
		    !document_.GetHistory().Redo()) {
			ShowError("Could not redo the edit.");
		}

		return true;
	default:
		return false;
	}
}

bool EditorScene::TryStartSceneFileAction(EditorAction action) {
	switch (action) {
	case EditorAction::OPEN:
	case EditorAction::BROWSE_LAST_EDITED_SCENE: {
		const bool locating = action == EditorAction::BROWSE_LAST_EDITED_SCENE;
		locatedScenePreviousPath_ = locating ? failedRestoredScene_ : std::filesystem::path{};
		openSceneDialog_.Show(FileDialogMode::OPEN,
		                      GetSceneDialogDirectory(locating ? failedRestoredScene_
		                                                       : document_.GetFilePath()),
		                      FileDialogFilter::SCENE,
		                      locating ? "Locate Last Edited Scene###FileDialog" : "");
		stage_ = DialogStage::OPEN_FILE;
		return true;
	}
	case EditorAction::SAVE:
		pendingAction_ = EditorAction::NONE;
		StartSave(false);
		return true;

	case EditorAction::SAVE_AS:
		pendingAction_ = EditorAction::NONE;
		StartSave(true);
		return true;

	case EditorAction::RELOAD_SCENE:
		pendingAction_ = EditorAction::NONE;

		if (!document_.GetFilePath().empty()) {
			sceneReloadDialog_.Show(
			    PathUtils::ToUtf8(document_.GetFilePath()),
			    document_.IsModified(), document_.GetHistory().GetStateCount() > 1);
			stage_ = DialogStage::CONFIRM_RELOAD;
		}

		return true;
	default:
		return false;
	}
}

bool EditorScene::TryQueueSceneChangeAction(EditorAction action, SceneObjectId openObject) {
	switch (action) {
	case EditorAction::OPEN_PROJECT_PATH:
	case EditorAction::OPEN_RECOVERY_PROJECT:
	case EditorAction::NEW:
	case EditorAction::RESTORE_RECOVERY:
	case EditorAction::IMPORT_SCENE:
	case EditorAction::EXIT:
		// 保存確認が終わるまで、実際の操作は保留する
		pendingAction_ = action;

		ConfirmSceneChanges();

		return true;

	case EditorAction::OPEN_PATH:
	case EditorAction::OPEN_SCENE_CHECK_REFERENCE:
	case EditorAction::OPEN_EXPORT_ISSUE:
	case EditorAction::OPEN_EXPORTED_SOURCE_SCENE:
		pendingOpenObject_ = openObject;
		pendingAction_ = action;
		ConfirmSceneChanges();
		return true;
	default:
		return false;
	}
}

void EditorScene::StartObjectCreationOrRemoval(EditorAction action) {
	switch (action) {
	case EditorAction::CREATE_CANVAS:
	case EditorAction::CREATE_UI_TEXT:
	case EditorAction::CREATE_UI_IMAGE:
	case EditorAction::CREATE_UI_BUTTON: {
		FinishEdit();
		std::string error;
		const auto kind =
		    action == EditorAction::CREATE_CANVAS      ? UIObjects::Kind::CANVAS
		    : action == EditorAction::CREATE_UI_TEXT   ? UIObjects::Kind::TEXT
		    : action == EditorAction::CREATE_UI_BUTTON ? UIObjects::Kind::BUTTON
		                                               : UIObjects::Kind::IMAGE;
		const auto id =
		    UIObjects::Create(document_.GetScene(), document_.GetHistory(),
		                      kind, selection_.GetActiveId(), error);
		if (!id)
			ShowError(error);
		else {
			selection_.SelectOnly(id);
			hierarchyPanel_.RequestReveal(id);
			inspectorPanel_.RequestInspect(id);
			windowFocusRequest_ = "Game";
		}

		return;
	}

	case EditorAction::CREATE_BOX:
		CreateObject(PrimitiveObjects::CreateBox());
		return;
	case EditorAction::CREATE_CAMERA:
		CreateCameraFromView();
		return;

	case EditorAction::DUPLICATE_OBJECTS:
		DuplicateSelectedObjects();
		return;

	case EditorAction::DELETE_OBJECTS:
		DeleteSelectedObjects();
		return;
	default:
		return;
	}
}

void EditorScene::StartAction(EditorAction action, SceneObjectId openObject) {
	if (stage_ != DialogStage::IDLE || closeApproved_ ||
	    action == EditorAction::NONE ||
	    (RequiresIdleEditor(action) && (playMode_.IsPlaying() || IsBusy()))) {
		return;
	}

	// 保存やUndoを実行する前に、編集中の値を確定する
	FinishEdit();

	if (TryStartProjectAction(action) ||
	    TryStartSettingsOrExportAction(action) ||
	    TryStartViewAction(action) ||
	    TryStartObjectEditAction(action) ||
	    TryStartSceneFileAction(action) ||
	    TryQueueSceneChangeAction(action, openObject)) {
		return;
	}

	StartObjectCreationOrRemoval(action);
}

const Scene *EditorScene::PrepareGameExport(SceneDocument &startup,
                                            GameExportOptions &options,
                                            std::string &error,
                                            std::vector<GameExportIssue> &issues) {
	try {
		const auto *scene = GetStartupSceneForRun(startup, false);
		if (!scene) {
			error = std::format(
			    "Could not load the project startup scene: {}\n{}\n"
			    "Right-click Startup Scene and choose a valid scene.",
			    PathUtils::ToUtf8(project_.GetStartupScene()), startup.GetError());
			issues.push_back({.message = error,
			                  .locationPath = project_.GetStartupScene()});
			return nullptr;
		}
		options.assetDirectories = assetSources_.ForScene(*scene);
		// 配布画面のウィンドウ設定を保ち、入力などは現在のゲーム設定を使う。
		auto config = exportConfig_;
		config.title = std::move(options.config.title);
		config.width = options.config.width;
		config.height = options.config.height;
		options.config = std::move(config);
		options.startupScenePath = scene == &document_.GetScene()
		                               ? document_.GetFilePath()
		                               : startup.GetFilePath();
		options.config.fallbackCamera = scene == &document_.GetScene()
		                                    ? cameraController_.GetPose()
		                                    : exportConfig_.fallbackCamera;
		return scene;
	} catch (const std::exception &issue) {
		error = issue.what();
		return nullptr;
	}
}

void EditorScene::ShowGameExport(bool returningToCheck) {
	exportCheckInterrupted_ = false;
	try {
		GameExportOptions options;
		const auto root = PathUtils::GetExecutableDirectory();
#if defined(_DEBUG)
		options.runtimeDirectory = root.parent_path() / L"Release";
#else
		options.runtimeDirectory = root;
#endif
		options.resourceDirectory = root / L"resources";
		options.destination = root / L"exports" / L"Game";
		const auto lastExport = preferences_.LastGameExport(project_.GetRoot());
		const auto lastParent = lastExport.parent_path();
		std::error_code statusError;
		if (!lastParent.empty() &&
		    PathUtils::IsValidFileName(lastExport.filename()) &&
		    std::filesystem::is_directory(lastParent, statusError)) {
			options.destination = lastExport;
		}
		options.config = exportConfig_;
		const auto startup = project_.GetStartupScene();
		const bool isCurrentScene = UsesEditingSceneForStartup(startup);
		if (isCurrentScene) {
			options.config.fallbackCamera = cameraController_.GetPose();
		}
		options.startupScenePath =
		    isCurrentScene ? document_.GetFilePath() : startup;
		if (exportDialog_.Show(std::move(options),
		                       isCurrentScene && document_.IsModified(),
		                       project_.GetRoot())) {
			if (returningToCheck && !isCurrentScene && document_.IsModified() &&
			    !document_.GetFilePath().empty()) {
				// 参照先シーンは保存済みの内容を検査するので、保存の選択を先に表示する。
				exportDialog_.MarkCheckStale();
			} else {
				CheckGameExport(true);
			}
		}
		stage_ = DialogStage::EXPORT_GAME;
	} catch (const std::exception &error) {
		Logger::Error(
		    std::format("EditorScene::PrepareExport: {}", error.what()));
		ShowError(
		    "Could not prepare game export. See the log for details.");
	}
}

void EditorScene::WriteGameExport() {
	SceneDocument startup;
	auto options = exportDialog_.GetOptions();
	std::string error;
	std::filesystem::path directory;
	std::vector<GameExporter::SceneSource> sceneSources;
	std::vector<GameExportIssue> issues;
	const auto *scene = PrepareGameExport(startup, options, error, issues);
	if (scene) {
		// 配布出力中は定期記録が進まないため、未保存の編集を先に記録する。
		RecordRecovery();
	}
	if (!scene || !GameExporter::Export(*scene, options, error, &issues, &directory, &sceneSources)) {
		exportDialog_.ShowExportFailure("Export failed: " + error, std::move(issues));
		stage_ = DialogStage::EXPORT_GAME;
		return;
	}

	Logger::Info("Game exported to " + PathUtils::ToUtf8(directory));
	if (project_.GetRoot().empty()) {
		exportConfig_ = options.config;
	}
	preferences_.RememberGameExport(project_.GetRoot(), directory);
	auto package = GameExporter::ReadPackageMetadata(directory);
	preferences_.RememberExportSceneSources(project_.GetRoot(), directory, sceneSources,
	                                       package.id);
	exportDialog_.CompleteExport();
	preferences_.gameExportDrafts.erase(project_.GetRoot());
	if (canSavePreferences_) {
		preferences_.Save();
	}
	exportResultDialog_.Show(directory, project_.GetRoot(), std::move(sceneSources), std::move(package));
	stage_ = DialogStage::EXPORT_RESULT;
}

void EditorScene::CheckGameExport(bool continueFromIssue) {
	SceneDocument startup;
	auto options = exportDialog_.GetOptions();
	std::string error;
	std::vector<GameExportIssue> issues;
	GameExporter::CheckSummary summary;
	const auto *scene = PrepareGameExport(startup, options, error, issues);
	if (scene && GameExporter::Check(*scene, options, error, &issues, &summary)) {
		constexpr double kBytesPerMiB = 1024.0 * 1024.0;
		const auto &includedScenes = summary.includedScenes;
		auto report = std::format("Export check passed. No files were written.\n"
		                          "Estimated output: {:.1f} MiB ({} files)",
		                          static_cast<double>(summary.contentBytes) / kBytesPerMiB,
		                          summary.fileCount);
		if (includedScenes.size() > 1) {
			report += std::format("\n\nAdditional scenes ({}):", includedScenes.size() - 1);
			for (std::size_t i = 1; i < includedScenes.size(); ++i) {
				const auto &path = includedScenes[i];
				report += std::format("\n{}", PathUtils::ToUtf8(path));
			}
		}
		exportDialog_.SetCheckResult(std::move(report));
		return;
	}

	if (issues.empty()) {
		issues.push_back({error});
	}
	exportDialog_.SetCheckResult({}, std::move(issues), continueFromIssue);
}

bool EditorScene::CanReturnToExportCheck() const {
	if (!exportCheckInterrupted_ || playMode_.IsPlaying()) {
		return false;
	}
	const auto &startup = project_.GetStartupScene();
	const auto &source = UsesEditingSceneForStartup(startup) ? document_.GetFilePath() : startup;
	return exportDialog_.CanResumeCheck(project_.GetRoot(), source);
}

void EditorScene::RevealGameExportObject(SceneObjectId object) {
	if (object == 0) {
		exportCheckInterrupted_ = true;
		return;
	}
	if (document_.GetScene().Contains(object)) {
		RevealReferenceObject(object);
		exportCheckInterrupted_ = true;
		return;
	}

	const bool hasUnsavedLinkedScene =
	    document_.IsModified() && !document_.GetFilePath().empty() &&
	    !UsesEditingSceneForStartup(project_.GetStartupScene());
	CheckGameExport(true);
	exportDialog_.Reopen(
	    hasUnsavedLinkedScene
	        ? "This object is absent from the editing scene. Save the scene before checking "
	          "to include your edits."
	        : "The reported object is no longer in the scene. The results were refreshed.");
	stage_ = DialogStage::EXPORT_GAME;
}

void EditorScene::BrowseStartupScene() {
	const auto startup = project_.GetStartupScene();
	auto initialPath = GetSceneDialogDirectory(startup);
	std::error_code error;
	if (!startup.empty() &&
	    std::filesystem::is_regular_file(startup, error) &&
	    PathUtils::IsSameFile(initialPath, startup.parent_path())) {
		initialPath /= startup.filename();
	}

	fileDialog_.Show(FileDialogMode::OPEN, initialPath, FileDialogFilter::SCENE,
	                 "Choose Startup Scene###FileDialog");
}

bool EditorScene::SetStartupScene(const std::filesystem::path &path,
                                  std::string &error) {
	if (!project_.CanUseAsStartupScene(path)) {
		error = "Choose a saved scene in the project's scenes folder.";
		return false;
	}

	SceneDocument candidate;
	const auto &config = project_.GetGameConfig();
	if (!candidate.Open(path)) {
		error = std::format("Could not set the startup scene: {}\n{}",
		                    PathUtils::ToUtf8(path), candidate.GetError());
		return false;
	}

	const auto previous = project_.GetStartupScene();
	const auto &previousSource = previous.empty() ? document_.GetFilePath() : previous;
	if (!project_.Save(config, candidate.GetFilePath(), error)) {
		return false;
	}

	exportDialog_.FollowStartupScene(project_.GetRoot(), previousSource,
	                                 project_.GetStartupScene());
	SaveEditorSession();
	return true;
}

bool EditorScene::OpenGameExport(std::filesystem::path directory) {
	if (!FileDialog::GameExportOpenProblem(directory).empty())
		return false;

	const auto &root = project_.GetRoot();
	const bool historyChanged = preferences_.LastOpenedGameExport(root) != directory;
	if (historyChanged) {
		preferences_.RememberOpenedGameExport(root, directory);
	}
	auto package = GameExporter::ReadPackageMetadata(directory);
	auto sceneSources = preferences_.ExportSceneSources(root, directory, package.id);
	if (historyChanged && !package.id.empty() && !sceneSources.empty()) {
		preferences_.RememberExportSceneSources(root, directory, sceneSources, package.id);
	}
	if (historyChanged && canSavePreferences_) {
		preferences_.Save();
	}
	exportResultDialog_.Show(std::move(directory), root, std::move(sceneSources), std::move(package));
	stage_ = DialogStage::EXPORT_RESULT;
	return true;
}

void EditorScene::ConfirmSceneChanges() {
	const bool exporting = pendingAction_ == EditorAction::WRITE_GAME_EXPORT;
	if (document_.IsModified() &&
	    (!exporting || !UsesEditingSceneForStartup(project_.GetStartupScene()))) {
		ShowSaveChangesConfirmation(exporting);
	} else {
		ExecutePendingAction();
	}
}

void EditorScene::ShowSaveChangesConfirmation(bool exporting) {
	const auto &sceneFile = recoverySourceFile_ ? *recoverySourceFile_
	                                           : document_.GetFilePath();
	auto name = PathUtils::ToUtf8(sceneFile);
	if (name.empty() && !recoverySourceFile_) {
		name = "Untitled";
	}
	std::string destination;
	const char *cancelLabel = "Cancel";
	switch (pendingAction_) {
	case EditorAction::OPEN:
		destination = PathUtils::ToUtf8(openSceneDialog_.GetSelectedPath());
		cancelLabel = "Back to Open Scene";
		break;
	case EditorAction::NEW_PROJECT:
	case EditorAction::OPEN_PROJECT:
		destination = PathUtils::ToUtf8(projectDialog_.GetSelectedPath());
		cancelLabel = "Back to Project Selection";
		break;
	case EditorAction::RESTORE_RECOVERY:
		destination = PathUtils::ToUtf8(pendingRecoveryPath_);
		cancelLabel = "Back to Scene Recovery";
		break;
	case EditorAction::OPEN_RECOVERY_PROJECT:
		destination = PathUtils::ToUtf8(recoveryDialog_.GetRequestedProject());
		cancelLabel = "Back to Scene Recovery";
		break;
	case EditorAction::OPEN_EXPORTED_SOURCE_SCENE:
		destination = PathUtils::ToUtf8(pendingOpenPath_);
		cancelLabel = "Back to Export Result";
		break;
	case EditorAction::OPEN_SCENE_CHECK_REFERENCE:
		destination = PathUtils::ToUtf8(pendingOpenPath_);
		cancelLabel = "Back to Scene Check";
		break;
	case EditorAction::OPEN_PATH:
	case EditorAction::OPEN_PROJECT_PATH:
	case EditorAction::OPEN_EXPORT_ISSUE:
		destination = PathUtils::ToUtf8(pendingOpenPath_);
		break;
	default:
		break;
	}
	saveChangesDialog_.Show(std::move(name), exporting,
	                        cancelLabel,
	                        std::move(destination), recoverySourceFile_.has_value());
	stage_ = DialogStage::CONFIRM_SAVE;
}

void EditorScene::CancelPendingAction() {
	const auto action = std::exchange(pendingAction_, EditorAction::NONE);
	pendingOpenPath_.clear();
	pendingOpenObject_ = 0;
	stage_ = DialogStage::IDLE;
	if (action == EditorAction::OPEN) {
		openSceneDialog_.RetrySelection();
		stage_ = DialogStage::OPEN_FILE;
	} else if (action == EditorAction::RESTORE_RECOVERY ||
	           action == EditorAction::OPEN_RECOVERY_PROJECT) {
		pendingRecoveryPath_.clear();
		recoveryDialog_.Reopen();
		stage_ = DialogStage::RECOVERY;
	} else if (action == EditorAction::OPEN_SCENE_CHECK_REFERENCE) {
		sceneCheckPanel_.Show();
	} else if (action == EditorAction::OPEN_EXPORTED_SOURCE_SCENE) {
		exportResultDialog_.Reopen();
		stage_ = DialogStage::EXPORT_RESULT;
	} else if (action == EditorAction::NEW_PROJECT || action == EditorAction::OPEN_PROJECT) {
		projectDialog_.RetrySelection();
		stage_ = action == EditorAction::NEW_PROJECT ? DialogStage::CREATE_PROJECT
		                                            : DialogStage::OPEN_PROJECT;
	} else if (action == EditorAction::WRITE_GAME_EXPORT ||
	    action == EditorAction::OPEN_EXPORT_ISSUE) {
		exportDialog_.Reopen();
		stage_ = DialogStage::EXPORT_GAME;
	}
}

void EditorScene::ExecutePendingNewScene() {
	try {
		SaveEditorSession();
		document_.New();
		OnUntitledSceneCreated();
	} catch (const std::exception &error) {
		Logger::Error(error.what());
		ShowError("Could not create the scene. See the log for details.");
	}
}

void EditorScene::ExecutePendingImportScene() {
	try {
		sceneImportDialog_.Show(assets_, assetsPanel_.GetOpenDirectory());
		stage_ = DialogStage::IMPORT_SCENE;
	} catch (const std::exception &error) {
		Logger::Error(
		    std::format("EditorScene::ImportScene: {}", error.what()));
		ShowError(
		    "Could not prepare scene import. See the log for details.");
	}
}

void EditorScene::ExecutePendingOpenScene() {
	if (OpenScene(openSceneDialog_.GetSelectedPath(), false, false,
	              locatedScenePreviousPath_)) {
		locatedScenePreviousPath_.clear();
		SaveEditorSession();
	} else {
		openSceneDialog_.RetrySelection(document_.GetError(), openSceneDialog_.GetSelectedPath());
		stage_ = DialogStage::OPEN_FILE;
	}
}

void EditorScene::ExecutePendingOpenPath(EditorAction action) {
	const auto object = std::exchange(pendingOpenObject_, SceneObjectId{0});
	auto path = std::exchange(pendingOpenPath_, std::filesystem::path{});
	if (!failedRestoredScene_.empty() && path == failedRestoredScene_) {
		std::error_code status;
		const auto resolved = std::filesystem::canonical(path, status);
		if (!status) {
			try {
				PathUtils::RelativeInside(project_.GetRoot(), resolved);
			} catch (const std::runtime_error &) {
				ShowError("The last edited scene points outside the current project.");
				return;
			}
		}
	}
	if (OpenScene(path, false)) {
		SaveEditorSession();
		if (object != 0) {
			RevealReferenceObject(object);
		}
	} else {
		ShowError(std::format("Could not open {}. The current scene was kept.\n{}",
		                      PathUtils::ToUtf8(path),
		                      document_.GetError()));
		failedSceneOpen_ = {
		    .path = std::move(path),
		    .objectId = object,
		    .fromSceneCheck = action == EditorAction::OPEN_SCENE_CHECK_REFERENCE,
		};
	}
}

void EditorScene::ExecutePendingOpenExportedScene() {
	const auto object = std::exchange(pendingOpenObject_, SceneObjectId{0});
	const auto path = std::exchange(pendingOpenPath_, std::filesystem::path{});
	if (!OpenScene(path, false)) {
		exportResultDialog_.ReopenWithError(std::format(
		    "Could not open the source scene: {}\n{}", PathUtils::ToUtf8(path), document_.GetError()));
		stage_ = DialogStage::EXPORT_RESULT;
		return;
	}
	SaveEditorSession();
	if (document_.GetScene().Contains(object)) {
		RevealReferenceObject(object);
	}
}

void EditorScene::ExecutePendingOpenExportIssue() {
	const auto object = std::exchange(pendingOpenObject_, SceneObjectId{0});
	if (!OpenScene(pendingOpenPath_, false)) {
		exportDialog_.Reopen("Could not open the referenced scene: " +
		                     document_.GetError());
		stage_ = DialogStage::EXPORT_GAME;
		return;
	}
	SaveEditorSession();
	RevealGameExportObject(object);
}

bool EditorScene::ExecutePendingProjectAction(EditorAction action) {
	switch (action) {
	case EditorAction::OPEN_PROJECT_PATH:
		SwitchProject(pendingOpenPath_, false, true);
		return true;

	case EditorAction::OPEN_RECOVERY_PROJECT: {
		const auto target = recoveryDialog_.GetRequestedProject();
		const auto snapshot = recoveryDialog_.GetSelectedPath();
		SwitchProject(target, false, false, snapshot);
		return true;
	}

	case EditorAction::NEW_PROJECT:
	case EditorAction::OPEN_PROJECT: {
		stage_ = action == EditorAction::NEW_PROJECT ? DialogStage::CREATE_PROJECT
		                                            : DialogStage::OPEN_PROJECT;
		const auto folder = projectDialog_.GetSelectedPath();
		SwitchProject(folder, action == EditorAction::NEW_PROJECT);
		startupProjectPicker_ = startupProjectPicker_ && stage_ == DialogStage::OPEN_PROJECT;
		return true;
	}
	default:
		return false;
	}
}

void EditorScene::ExecutePendingAction() {
	const auto action = std::exchange(pendingAction_, EditorAction::NONE);
	stage_ = DialogStage::IDLE;

	if (ExecutePendingProjectAction(action))
		return;

	switch (action) {
	case EditorAction::WRITE_GAME_EXPORT:
		WriteGameExport();
		return;

	case EditorAction::EXPORT_GAME:
		ShowGameExport(CanReturnToExportCheck());
		return;

	case EditorAction::NEW:
		ExecutePendingNewScene();
		return;

	case EditorAction::IMPORT_SCENE:
		ExecutePendingImportScene();
		return;

	case EditorAction::OPEN:
		ExecutePendingOpenScene();
		return;

	case EditorAction::OPEN_PATH:
	case EditorAction::OPEN_SCENE_CHECK_REFERENCE:
		ExecutePendingOpenPath(action);
		return;

	case EditorAction::OPEN_EXPORTED_SOURCE_SCENE:
		ExecutePendingOpenExportedScene();
		return;

	case EditorAction::OPEN_EXPORT_ISSUE:
		ExecutePendingOpenExportIssue();
		return;

	case EditorAction::RESTORE_RECOVERY:
		RestoreRecovery();
		return;

	case EditorAction::EXIT:
		closeApproved_ = true;
		return;

	default:
		return;
	}
}

void EditorScene::UpdateReferencesAfterSaveAs(
    const std::filesystem::path &previousPath, const std::filesystem::path &startup) {
	if (!failedRestoredScene_.empty() &&
	    project_.CanUseAsStartupScene(document_.GetFilePath())) {
		failedRestoredScene_.clear();
	}
	if (previousPath != document_.GetFilePath()) {
		sceneCheckPanel_.RequestRecheckIfOpen();
	}
	if (playFailureReplay_ && playFailureReplay_->followsEditingScene &&
	    playFailureReplay_->path == previousPath) {
		playFailureReplay_->path = document_.GetFilePath();
	}
	if (playFailureReplay_ &&
	    playFailureReplay_->failedScene == previousPath) {
		playFailureReplay_->failedScene = document_.GetFilePath();
	}
	if (startup.empty()) {
		exportDialog_.FollowSavedScene(project_.GetRoot(), previousPath,
		                              document_.GetFilePath());
	}
	if (!startup.empty() && !previousPath.empty() &&
	    PathUtils::IsSameFile(previousPath, startup) &&
	    !PathUtils::IsSameFile(document_.GetFilePath(), startup)) {
		const bool canUseSavedScene =
		    project_.CanUseAsStartupScene(document_.GetFilePath());
		Logger::Info(std::format(
		    "Project startup scene: {}. {}", PathUtils::ToUtf8(startup),
		    canUseSavedScene
		        ? "To use the newly saved scene, select it under File > Startup Scene > Choose Startup Scene."
		        : "Save the new scene in the project's scenes folder to use it as startup."));
	}
}

void EditorScene::SaveSceneAsSelected(bool retryingSave) {
	const auto previousPath = document_.GetFilePath();
	const auto startup = project_.GetStartupScene();
	SaveEditorSession();
	if (!document_.SaveAs(fileDialog_.GetSelectedPath(),
	                     !retryingSave && !previousPath.empty() &&
	                         fileDialog_.IsOverwriteConfirmed())) {
		fileDialog_.RetrySelection(
		    document_.HasSaveConflict()
		        ? "The scene changed outside the editor. Choose a different "
		          "file name to preserve both versions."
		        : document_.GetError(),
		    fileDialog_.GetSelectedPath());
		return;
	}

	UpdateReferencesAfterSaveAs(previousPath, startup);
	RecordSceneSave();
	assets_.Refresh();
	const bool continuingExport =
	    pendingAction_ == EditorAction::WRITE_GAME_EXPORT;
	if (continuingExport && !startup.empty() &&
	    !PathUtils::IsSameFile(startup, document_.GetFilePath()) &&
	    (previousPath.empty() ||
	     !PathUtils::IsSameFile(previousPath, document_.GetFilePath()))) {
		pendingAction_ = EditorAction::NONE;
		CheckGameExport(true);
		exportDialog_.Reopen(std::format(
		    "Saved a separate scene to {}. Export still starts from {} "
		    "and follows the saved scene links. Review the check before exporting.",
		    PathUtils::ToUtf8(document_.GetFilePath()), PathUtils::ToUtf8(startup)));
		stage_ = DialogStage::EXPORT_GAME;
		return;
	}
	ExecutePendingAction();
}

void EditorScene::RecordSceneSave() {
	recentScenes_.Add(document_.GetFilePath());
	SaveEditorSession();
	ClearRecovery();
}

void EditorScene::StartSave(bool saveAs) {
	if (!saveAs && !document_.GetFilePath().empty()) {
		if (document_.Save()) {
			RecordSceneSave();
			const auto &savedPath = document_.GetFilePath();
			const auto &scenes = assets_.GetScenes();
			const auto &targets = assets_.GetSceneTargets();
			if (!assets_.GetError().empty() ||
			    (std::ranges::find(scenes, savedPath) == scenes.end() &&
			     std::ranges::find(targets, savedPath) == targets.end())) {
				assets_.Refresh();
			}
			ExecutePendingAction();
		} else {
			ShowSceneSaveError();
		}

		return;
	}

	const auto &current = document_.GetFilePath();
	const auto directory = GetSceneDialogDirectory(current);
	auto path = directory / current.filename();
	if (recoverySourceFile_) {
		path = GetRecoveredScenePath();
	} else if (current.empty()) {
		path = directory / L"Untitled.scene.json";
		try {
			const auto parent = PathUtils::ResolveFromExecutable(path).parent_path();
			path = parent / AssetFolders::SuggestAvailableName(parent, L"Untitled", L".scene.json");
		} catch (const std::filesystem::filesystem_error &) {
			// 初期フォルダを確認できない場合も、保存先を手動で選べるようにする。
		}
	}
	fileDialog_.Show(current.empty() ? FileDialogMode::SAVE_NEW : FileDialogMode::SAVE,
	                 path);

	stage_ = DialogStage::SAVE_FILE;
}

void EditorScene::CreateCameraFromView() {
	const auto object = CameraObjects::CreateFromView(
	    cameraController_.GetPose(), sceneProjection_);

	if (!object) {
		ShowError("The Scene view camera pose or projection is invalid. No "
		          "Camera was created.");
		return;
	}

	CreateObject(*object);
}

void EditorScene::CreateObject(SceneObject object) {
	try {
		FinishEdit();

		if (object.collider && object.HasMesh()) {
			Collider fitted;

			if (!GetFittedCollider(object, fitted)) {
				ShowError("Could not load the built-in model. No object was "
				          "created.");
				return;
			}

			object.collider = fitted;
		}

		auto ids = document_.GetHistory().CreateObjects({std::move(object)});

		if (ids.empty()) {
			ShowError("Could not create the object.");
			return;
		}

		selection_.Set(std::move(ids));
		hierarchyPanel_.RequestReveal(selection_.GetActiveId());
	} catch (const std::exception &error) {
		Logger::Error(
		    std::format("EditorScene::CreateObject: {}", error.what()));
		ShowError("Could not create the object. See the log for details.");
	}
}

void EditorScene::FitCollider(SceneObjectId id) {
	try {
		FinishEdit();
		const auto *object = document_.GetScene().FindObject(id);

		if (!object)
			return;

		Collider collider;

		if (!GetFittedCollider(*object, collider)) {
			ShowError("Could not fit the collider to the model. See the log "
			          "for details.");
			return;
		}

		if (!document_.GetHistory().SetCollider(id, collider)) {
			ShowError("Could not set a collider at this transform.");
		}
	} catch (const std::exception &error) {
		Logger::Error(
		    std::format("EditorScene::FitCollider: {}", error.what()));
		ShowError("Could not configure the collider. See the log for details.");
	}
}

bool EditorScene::GetFittedCollider(const SceneObject &object,
                                    Collider &collider) {
	if (!object.collider || !object.HasMesh()) {
		return false;
	}

	Collider fitted = *object.collider;
	const auto model = models_.Load(object.mesh->modelPath);
	std::array<DirectX::XMFLOAT3, 8> corners;

	if (!models_.GetLocalBounds(model, corners) ||
	    !ColliderUtils::FitToPoints(corners, fitted)) {
		return false;
	}

	collider = fitted;
	return true;
}

void EditorScene::SetCameraView(CameraView view) {
	DirectX::XMFLOAT3 center{};

	if (selection_.GetCount() == 1) {
		if (!SceneHierarchy::GetWorldPosition(document_.GetScene(),
		                                      selection_.GetActiveId(), center))
			return;
	} else if (selection_.GetCount() > 1) {
		Transform pivot;

		if (!SelectionPivot::Make(document_.GetScene(), selection_,
		                          SelectionPivot::Mode::CENTER, pivot)) {
			return;
		}

		center = pivot.translation;
	}

	if (!cameraController_.SetView(view, center)) {
		Logger::Warning(
		    "EditorScene: 指定した方向へカメラを切り替えられませんでした。");
		return;
	}

	frameRequest_ = FrameRequest::NONE;
	ShowSceneView();
}

std::filesystem::path
EditorScene::GetSceneDialogDirectory(const std::filesystem::path &scene) const {
	std::error_code error;
	if (project_.GetRoot().empty()) {
		const auto folder = scene.parent_path();
		if (std::filesystem::is_directory(folder, error)) {
			return folder;
		}

		const auto &assets = assetSources_.GetDirectory();
		return assets.is_absolute() && std::filesystem::is_directory(assets, error)
		           ? assets
		           : std::filesystem::path{};
	}

	const auto scenes = project_.GetScenesDirectory();
	if (!std::filesystem::is_directory(scenes, error)) {
		return std::filesystem::is_directory(project_.GetRoot(), error)
		           ? project_.GetRoot()
		           : std::filesystem::path{};
	}

	if (scene.empty()) {
		return scenes;
	}

	try {
		const auto root = std::filesystem::canonical(scenes);
		const auto folder = std::filesystem::weakly_canonical(scene.parent_path());
		for (auto relative = PathUtils::RelativeInside(root, folder);
		     !relative.empty(); relative = relative.parent_path()) {
			if (std::filesystem::is_directory(root / relative, error)) {
				return root / relative;
			}
		}
	} catch (const std::runtime_error &) {
		// プロジェクト外のシーンや解決できない場所では既定の一覧を開く。
	}
	return scenes;
}

std::filesystem::path EditorScene::GetRecoveredScenePath() const {
	const auto &source = recoverySourceFile_.value();
	const auto stem = SceneFileStem(source);
	const auto directory = GetSceneDialogDirectory(source);
	auto base = stem.native() + L".recovered";
	const std::wstring extension = L".scene.json";
	if (!PathUtils::IsValidFileName(base + extension)) {
		base = L"Recovered";
	}

	try {
		const auto parent = PathUtils::ResolveFromExecutable(directory / (base + extension)).parent_path();
		try {
			return parent / AssetFolders::SuggestAvailableName(parent, base, extension);
		} catch (const std::invalid_argument &) {
			// 元の名前では連番を付けられない場合、短い名前で探す。
			return parent / AssetFolders::SuggestAvailableName(parent, L"Recovered", extension);
		}
	} catch (const std::filesystem::filesystem_error &) {
		// フォルダを検査できない場合は、保存画面で別の場所を選べるようにする。
		return directory / (base + extension);
	}
}

std::filesystem::path EditorScene::GetSceneCopyPath() const {
	const auto &currentPath = document_.GetFilePath();
	if (currentPath.empty() && recoverySourceFile_) {
		return GetRecoveredScenePath();
	}

	const auto stem = SceneFileStem(currentPath);
	const auto directory = GetSceneDialogDirectory(currentPath);
	const auto searchDirectory = directory.empty()
	                                 ? PathUtils::GetExecutableDirectory()
	                                 : directory;
	auto copyStem = stem.native() + L".copy";
	const std::wstring extension = L".scene.json";
	if (!PathUtils::IsValidFileName(copyStem + extension)) {
		copyStem = L"Scene.copy";
	}

	try {
		return searchDirectory / AssetFolders::SuggestAvailableName(
		                             searchDirectory, copyStem, extension);
	} catch (const std::filesystem::filesystem_error &) {
		// 元の場所を確認できない場合も、保存画面から別の場所を選べるようにする。
		return PathUtils::GetExecutableDirectory() / (copyStem + extension);
	}
}

void EditorScene::StartSaveCopyAndReload(bool fromConflict) {
	try {
		fileDialog_.Show(FileDialogMode::SAVE_NEW, GetSceneCopyPath(),
		                 FileDialogFilter::SCENE, "Save Copy###FileDialog");
		stage_ = fromConflict ? DialogStage::SAVE_CONFLICT_COPY_AND_RELOAD
		         : DialogStage::SAVE_COPY_AND_RELOAD;
	} catch (const std::exception &error) {
		Logger::Error(
		    std::format("EditorScene::StartSaveCopyAndReload: {}", error.what()));
		if (fromConflict) {
			errorActionMessage_ = error.what();
			errorOpenRequested_ = true;
			stage_ = DialogStage::ERROR;
		} else {
			ShowError(
			    "Could not select a copy destination. See the log for details.");
		}
	}
}

void EditorScene::ReloadScene(const std::filesystem::path &copy) {
	const auto original = document_.GetFilePath();
	const auto action = pendingAction_;
	if (OpenScene(original, false)) {
		stage_ = DialogStage::IDLE;
		SaveEditorSession();
		if (action != EditorAction::NONE) {
			ExecutePendingAction();
		}
		return;
	}

	auto message = copy.empty() ? std::string{}
	                           : std::format("Saved a copy to {}. ", PathUtils::ToUtf8(copy));
	message += std::format("Could not reload {}. The editing scene was kept.\n{}",
	                       PathUtils::ToUtf8(original), document_.GetError());
	ShowError(std::move(message));
	failedSceneOpen_ = {.path = original, .reloadBackup = copy};
	pendingAction_ = action;
}

bool EditorScene::CanInsertAssetObjects() const {
	return !(playMode_.IsPlaying() || IsBusy() || gizmo_.IsUsing() ||
	         gizmoEditActive_ || sceneViewPanel_.IsSelecting());
}

void EditorScene::AppendPrefab(const std::filesystem::path &path) {
	if (!CanInsertAssetObjects()) {
		return;
	}

	try {
		Scene source;
		std::string error;

		if (!PrefabSerializer::Load(path, source, error)) {
			ShowError(error.empty() ? "Could not read the asset objects. The "
			                          "current scene was kept."
			                        : error);
			return;
		}

		auto sources = assetSources_;

		sources.Register(
		    PathUtils::ResolveFromExecutable(assets_.GetRootDirectory()));

		auto ids = PrefabInstances::Instantiate(path, source,
		                                        document_.GetHistory(), error);
		if (ids.empty()) {
			ShowError(error.empty() ? "The asset has no objects to add, or its "
			                          "settings are invalid."
			                        : error);
			return;
		}

		assetSources_ = std::move(sources);
		selection_.Set(std::move(ids));
		hierarchyPanel_.RequestReveal(selection_.GetActiveId());
	} catch (const std::exception &error) {
		Logger::Error(
		    std::format("EditorScene::AppendPrefab: {}", error.what()));
		ShowError(
		    "Could not add the prefab. See the log for details.");
	}
}

bool EditorScene::PlaceDroppedObjects(const std::filesystem::path &path,
                                      const Ray &ray) {
	if (!CanInsertAssetObjects()) {
		return false;
	}

	try {
		SceneDocument source;
		const bool prefab = PrefabSerializer::IsPrefabPath(path);
		std::string error;
		const bool loaded =
		    prefab ? PrefabSerializer::Load(path, source.GetScene(), error)
		           : source.Open(path);
		if (!loaded) {
			ShowError(std::format("Could not load {} for placement.\n{}",
			                      PathUtils::ToUtf8(path),
			                      prefab ? error : source.GetError()));
			return false;
		}

		if (!ScenePlacement::Place(
		        source.GetScene(), document_.GetScene(), ray, models_,
		        gizmo_.IsSnapping()
		            ? std::optional{gizmo_.GetSnapSettings().translation}
		            : std::nullopt,
		        sceneGrid_.GetSettings().height)) {
			ShowError("Could not position the scene objects. No objects were "
			          "added. See the log for details.");
			return false;
		}
		auto sources = assetSources_;
		if (prefab) {
			sources.Register(
			    PathUtils::ResolveFromExecutable(assets_.GetRootDirectory()));
		}

		auto ids =
		    prefab ? PrefabInstances::Instantiate(path, source.GetScene(),
		                                          document_.GetHistory(), error)
		           : SceneObjects::Append(source.GetScene(),
		                                  document_.GetHistory());
		if (ids.empty()) {
			ShowError(error.empty() ? "Could not add the positioned objects. "
			                          "No objects were added."
			                        : error);
			return false;
		}

		assetSources_ = std::move(sources);
		selection_.Set(std::move(ids));
		hierarchyPanel_.RequestReveal(selection_.GetActiveId());
		return true;
	} catch (const std::exception &error) {
		Logger::Error(
		    std::format("EditorScene::PlaceDroppedObjects: {}", error.what()));
		ShowError("Could not place scene objects. See the log for details.");
		return false;
	}
}

void EditorScene::UpdateRecovery(float deltaTime) {
	if (!recovery_.IsReady()) {
		return;
	}

	if (!document_.IsModified()) {
		if (recoveryWasDirty_) {
			ClearRecovery();
		}

		recoveryWasDirty_ = false;
		recoveryElapsed_ = 0;
		return;
	}

	recoveryWasDirty_ = true;
	recoveryElapsed_ = (std::min)(SceneRecovery::kIntervalSeconds,
	                              recoveryElapsed_ + deltaTime);
	if (recoveryElapsed_ < SceneRecovery::kIntervalSeconds || IsBusy() ||
	    playMode_.IsPlaying() || document_.GetHistory().IsEditing() ||
	    gizmo_.IsUsing() || gizmoEditActive_ || sceneViewPanel_.IsSelecting() ||
	    ImGui::IsAnyItemActive()) {
		return;
	}
	RecordRecovery();
}

void EditorScene::RecordRecovery() {
	recoveryElapsed_ = 0;

	if (!document_.IsModified() || !recovery_.IsReady()) {
		return;
	}

	std::string error;

	const auto &sourceFile = recoverySourceFile_ ? *recoverySourceFile_
	                                             : document_.GetFilePath();
	const auto view = cameraController_.GetViewState();
	if (!recovery_.Record(document_.GetScene(), sourceFile,
	                      assetSources_, exportConfig_, error, &view, selection_.GetIds())) {
		Logger::Error("EditorScene::RecordRecovery: " + error);
		return;
	}

	if (!restoredRecoveryPath_.empty()) {
		if (!document_.GetFilePath().empty() &&
		    PathUtils::IsSameFile(restoredRecoveryPath_,
		                          document_.GetFilePath())) {
			restoredRecoveryPath_.clear();
		} else if (recovery_.Remove(restoredRecoveryPath_, error)) {
			restoredRecoveryPath_.clear();
		} else {
			Logger::Error("EditorScene::RemoveRecovery: " + error);
		}
	}
}

void EditorScene::ClearRecovery(
    const std::filesystem::path &protectedRecovery) {
	recoveryElapsed_ = 0;
	recoverySourceFile_.reset();
	std::string error;

	if (!recovery_.Clear(document_.GetFilePath(), error)) {
		Logger::Error("EditorScene::ClearRecovery: " + error);
	}

	if (!restoredRecoveryPath_.empty()) {
		const auto &protectedCandidate =
		    pendingAction_ == EditorAction::RESTORE_RECOVERY
		        ? pendingRecoveryPath_
		        : protectedRecovery;
		if (!protectedCandidate.empty() &&
		    PathUtils::IsSameFile(restoredRecoveryPath_, protectedCandidate)) {
			restoredRecoveryPath_.clear();
		} else if (!document_.GetFilePath().empty() &&
		           PathUtils::IsSameFile(restoredRecoveryPath_,
		                                 document_.GetFilePath())) {
			restoredRecoveryPath_.clear();
		} else if (recovery_.Remove(restoredRecoveryPath_, error)) {
			restoredRecoveryPath_.clear();
		} else {
			Logger::Error("EditorScene::RemoveRecovery: " + error);
		}
	}
}

void EditorScene::ShowRecovery(bool automatic) {
	std::vector<SceneRecovery::Entry> entries;
	std::string error;
	const auto projectAssets = project_.GetRoot().empty()
	                               ? std::filesystem::path{}
	                               : project_.GetAssetsDirectory();
	const bool enumerated = recovery_.Enumerate(entries, error);
	if (automatic) {
		if (!enumerated) {
			Logger::Error("EditorScene::Recovery: " + error);
			return;
		}
		if (std::ranges::none_of(entries, [&](const auto &entry) {
			    return entry.CanRestore(projectAssets);
		    })) {
			return;
		}
	}
	recoveryDialog_.Show(std::move(entries), projectAssets, std::move(error));
	stage_ = DialogStage::RECOVERY;
}

void EditorScene::RestoreRecovery() {
	try {
		SceneRecovery::Snapshot snapshot;
		std::string error;

		if (!recovery_.Read(pendingRecoveryPath_, snapshot, error)) {
			recoveryDialog_.Refresh(recovery_);
			recoveryDialog_.Reopen("Could not read the recovery file: " + error);
			stage_ = DialogStage::RECOVERY;
			return;
		}

		if (!project_.GetRoot().empty() &&
		    !PathUtils::IsSameFile(project_.GetAssetsDirectory(),
		                           snapshot.assets.GetDirectory())) {
			recoveryDialog_.Refresh(recovery_);
			recoveryDialog_.Reopen("This recovery belongs to a different Assets folder.");
			stage_ = DialogStage::RECOVERY;
			return;
		}

		AssetDatabase assets(snapshot.assets.GetDirectory(),
		                     project_.GetRoot().empty()
		                         ? std::filesystem::path{}
		                         : project_.GetScenesDirectory());
		const bool assetsReady = assets.Refresh();
		const auto previousAssetFolder =
		    PathUtils::IsSameFile(assets_.GetRootDirectory(), assets.GetRootDirectory())
		        ? assetsPanel_.GetOpenDirectory() : std::filesystem::path{};
		auto restoredPath = pendingRecoveryPath_;
		SaveEditorSession();
		document_.GetScene().AdoptValidated(snapshot.scene);
		document_.SetUntitled();
		ForgetUntitledPlayFailureReplay();
		exportDialog_.ForgetUntitledDraft();
		ClearRecovery(pendingRecoveryPath_);
		recoverySourceFile_ = std::move(snapshot.sourceFile);
		assetSources_ = std::move(snapshot.assets);
		if (project_.GetRoot().empty()) {
			exportConfig_ = std::move(snapshot.game);
		}
		assets_ = std::move(assets);
		restoredRecoveryPath_.swap(restoredPath);
		sceneCheckPanel_.Reset();
		clipboard_.DetachExternalReferences();
		frameRequest_ = FrameRequest::NONE;
		gizmo_.Cancel();
		gizmoEditActive_ = false;
		RestoreSceneViewAndSelection(*recoverySourceFile_, &snapshot);
		pendingPlayCamera_ = 0;
		inspectorPanel_.Clear();
		assetsPanel_.Clear();
		assetsPanel_.RestoreDirectory(previousAssetFolder, assets_);
		stage_ = DialogStage::IDLE;
		RecordRecovery();
		if (!assetsReady) {
			Logger::Warning("Scene restored, but the Assets list could not be loaded: " +
			                    assets_.GetError(),
			                assetSources_.GetDirectory());
			consolePanel_.Show();
		}
	} catch (const std::exception &error) {
		Logger::Error(
		    std::format("EditorScene::RestoreRecovery: {}", error.what()));
		ShowError("Could not restore the scene. See the log for details.");
	}
}

std::vector<std::filesystem::path>
EditorScene::CheckAssetReferences(bool recycle) {
	try {
		const auto &assets = assets_.GetRootDirectory();

		if (!assets.is_absolute() || pendingAssetPaths_.empty()) {
			throw std::runtime_error("Choose items inside editable Assets.");
		}

		const auto root = std::filesystem::canonical(assets);
		for (const auto &path : pendingAssetPaths_) {
			const auto status = std::filesystem::symlink_status(path);

			if (!path.is_absolute() ||
			    (!std::filesystem::is_regular_file(status) &&
			     !std::filesystem::is_directory(status))) {
				throw std::runtime_error("Choose a file or folder inside Assets.");
			}

			auto target = std::filesystem::canonical(path);
			const auto relative = PathUtils::RelativeInside(root, target);

			if (relative.empty() ||
			    PathUtils::RelativeInside(root, path.lexically_normal()) != relative) {
				throw std::runtime_error(
				    "Choose an item inside Assets without using a redirected path.");
			}

		}

		const auto &project = project_.GetRoot();
		AssetUsage::Paths targets;
		assetReferences_ = AssetUsage::Find(
		    pendingAssetPaths_, project.empty() ? root : project,
		    document_.GetScene(), document_.GetFilePath(), project_.GetStartupScene(),
		    recycle ? &targets : nullptr, &document_.GetHistory());
		return targets;
	} catch (const std::exception &error) {
		assetReferences_ = {{std::string("Could not verify asset references.\n") +
		                     error.what()}};
		return {};
	}
}

void EditorScene::DrawAssetReferenceSelection(bool recycle) {
	ui_.Text(std::format("{} item(s) selected", pendingAssetPaths_.size()));
	if (!recycle || !assetReferences_.empty()) {
		ui_.SameLine();
		if (ui_.Button("Refresh References")) {
			CheckAssetReferences(recycle);
		}
	}

	const auto assetLabel = [&](const std::filesystem::path &path) {
		return PathUtils::ToUtf8(path.lexically_relative(assets_.GetRootDirectory()));
	};
	if (pendingAssetPaths_.size() == 1) {
		ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 500.0f);
		ui_.Text(assetLabel(pendingAssetPaths_.front()));
		ImGui::PopTextWrapPos();
	} else if (!pendingAssetPaths_.empty()) {
		const float selectionHeight = (std::min)(
		    90.0f, ImGui::GetTextLineHeightWithSpacing() *
		               static_cast<float>(pendingAssetPaths_.size()) +
		               2.0f * ImGui::GetStyle().WindowPadding.y);
		if (ui_.BeginChild("RecycleSelection", 500.0f, selectionHeight)) {
			for (const auto &path : pendingAssetPaths_)
				ui_.Text(assetLabel(path));
		}
		ui_.EndChild();
	}
}

void EditorScene::DrawAssetReferenceRow(
    std::size_t i, const AssetUsage::Reference &source,
    std::optional<AssetUsage::Reference> &destination,
    std::filesystem::path &sourceToReveal) {
	ImGui::TextWrapped("%s", source.message.c_str());
	ImGui::PushID(static_cast<int>(i));
	const bool canShowObject = source.editingScene || !source.scenePath.empty();
	if (canShowObject) {
		if (ui_.Button(source.editingScene ? "Show Object"
		                                  : "Open Scene and Show Object")) {
			destination = source;
		}
	}
	if (!source.sourcePath.empty()) {
		if (canShowObject) {
			ImGui::SetItemTooltip("Right-click to show the source file in Assets.");
			if (ImGui::BeginPopupContextItem("ReferenceActions")) {
				if (ui_.MenuItem("Show Source in Assets"))
					sourceToReveal = source.sourcePath;
				ImGui::EndPopup();
			}
		} else if (ui_.Button("Show Source in Assets")) {
			sourceToReveal = source.sourcePath;
		}
		const auto sourcePath = PathUtils::ToUtf8(source.sourcePath);
		if (source.message.find(sourcePath) == std::string::npos) {
			ImGui::TextWrapped("Source: %s", sourcePath.c_str());
		}
	}
	ImGui::PopID();
}

void EditorScene::DrawAssetReferenceList(
    bool recycle, std::optional<AssetUsage::Reference> &destination,
    std::filesystem::path &sourceToReveal) {
	if (!assetReferences_.empty()) {
		ui_.Text(recycle ? "The selection could not be moved. References or errors:"
		                 : "External references or items that could not be checked:");
		const bool searchable = assetReferences_.size() > 1;
		if (searchable) {
			ui_.InputText("Search References", assetReferenceFilter_);
			ImGui::SetItemTooltip("Search reference details or paste a source path.");
		}
		const std::string_view filter = searchable ? std::string_view(assetReferenceFilter_)
		                                           : std::string_view{};
		const auto searchPath = PathUtils::FromPathSearch(filter);
		const auto matches = [&](const AssetUsage::Reference &source) {
			return source.message.find(filter) != std::string::npos ||
			       PathUtils::MatchesPathSearch(source.scenePath, searchPath) ||
			       PathUtils::MatchesPathSearch(source.sourcePath, searchPath) ||
			       (source.editingScene &&
			        PathUtils::MatchesPathSearch(document_.GetFilePath(), searchPath));
		};
		if (ui_.BeginChild("AssetReferences", 500.0f, 160.0f)) {
			bool hasMatches = false;
			for (std::size_t i = 0; i < assetReferences_.size(); ++i) {
				const auto &source = assetReferences_[i];
				if (!matches(source)) {
					continue;
				}
				hasMatches = true;
				DrawAssetReferenceRow(i, source, destination, sourceToReveal);
			}
			if (!hasMatches)
				ui_.Text("No references match the search.");
		}
		ui_.EndChild();
	} else if (!recycle) {
		ui_.Text("No external references found.");
	}
}

bool EditorScene::RecycleUnreferencedAssets() {
	auto targets = CheckAssetReferences(true);

	if (!targets.empty() && assetReferences_.empty()) {
		std::size_t completed = 0;
		std::string error;

		for (const auto &target : targets) {
			if (!ShellUtils::RecycleAsset(target, error)) {
				assetReferences_ = {{
				    std::format("{} of {} items moved.\n{}\n{}", completed,
				                targets.size(), PathUtils::ToUtf8(target), error)}};
				break;
			}
			++completed;
		}

		if (completed != 0) {
			assets_.Refresh();
			assetsPanel_.RemoveMissingPaths();
		}

		const bool close = completed == targets.size();
		if (!close && completed != 0) {
			// 移動済みの項目は除き、残りだけを次の参照検査の対象にする。
			targets.erase(targets.begin(), targets.begin() + completed);
			pendingAssetPaths_ = std::move(targets);
		}
		return close;
	}
	return false;
}

void EditorScene::NavigateToAssetReference(
    std::optional<AssetUsage::Reference> &destination,
    const std::filesystem::path &sourceToReveal) {
	if (!sourceToReveal.empty()) {
		assetsPanel_.RequestReveal(sourceToReveal);
	} else if (destination) {
		if (destination->editingScene) {
			RevealReferenceObject(destination->objectId);
		} else {
			pendingOpenPath_ = std::move(destination->scenePath);
			StartAction(EditorAction::OPEN_PATH, destination->objectId);
		}
	}
}

void EditorScene::DrawAssetReferences(bool recycle) {
	const char *title =
	    recycle ? "Move Asset to Recycle Bin" : "Asset References";

	if (!ImGui::IsPopupOpen(title)) {
		ui_.OpenPopup(title);
	}

	if (!ui_.BeginPopupModal(title)) {
		return;
	}

	DrawAssetReferenceSelection(recycle);

	std::optional<AssetUsage::Reference> destination;
	std::filesystem::path sourceToReveal;
	DrawAssetReferenceList(recycle, destination, sourceToReveal);

	bool close = false;

	if (recycle && assetReferences_.empty() &&
	    ui_.Button("Move to Recycle Bin")) {
		close = RecycleUnreferencedAssets();
		ui_.SameLine();
	}

	const bool canRecycle = recycle && assetReferences_.empty();
	const bool navigating = destination || !sourceToReveal.empty();
	if (ui_.Button(canRecycle ? "Cancel" : "Close") ||
	    ImGui::IsKeyPressed(ImGuiKey_Escape) || close || navigating) {
		ui_.CloseCurrentPopup();
		pendingAssetPaths_.clear();
		assetReferences_.clear();
		stage_ = DialogStage::IDLE;
	}

	ui_.EndPopup();

	NavigateToAssetReference(destination, sourceToReveal);
}

void EditorScene::RevealReferenceObject(SceneObjectId id) {
	if (!document_.GetScene().Contains(id)) {
		ShowError("The referencing object no longer exists in this scene.");
		return;
	}

	try {
		selection_.SelectOnly(id);
		inspectorPanel_.Clear();
		inspectorPanel_.RequestInspect(id);
		hierarchyPanel_.RequestReveal(id);
	} catch (const std::exception &error) {
		Logger::Error(std::format(
		    "EditorScene::RevealReferenceObject: {}", error.what()));
		ShowError("Could not select the referencing object.");
	}
}

bool EditorScene::RelocateAssets(const AssetUsage::Moves &moves,
                                 std::string &error,
                                 std::filesystem::path &failurePath,
                                 bool *nameConflict) {
	if (!AssetUsage::Relocate(moves, assets_.GetRootDirectory(), document_,
	                          project_, error, failurePath, clipboard_, nameConflict)) {
		return false;
	}
	assetsPanel_.RelocatePaths(moves, assets_.GetRootDirectory());
	sceneCheckPanel_.OnAssetsMoved(moves);
	exportDialog_.FollowMovedScene(project_.GetRoot(), moves);
	exportResultDialog_.OnAssetsMoved(moves);
	failedRestoredScene_ = PathUtils::AfterMove(failedRestoredScene_, moves);
	if (recoverySourceFile_) {
		*recoverySourceFile_ = PathUtils::AfterMove(*recoverySourceFile_, moves);
	}
	if (playFailureReplay_) {
		playFailureReplay_->path = PathUtils::AfterMove(playFailureReplay_->path, moves);
		playFailureReplay_->scriptPath = PathUtils::AfterMove(playFailureReplay_->scriptPath, moves);
		if (playFailureReplay_->failedScene) {
			auto &path = *playFailureReplay_->failedScene;
			path = PathUtils::AfterMove(path, moves);
		}
	}

	assets_.Refresh();
	std::vector<std::filesystem::path> destinations;
	destinations.reserve(moves.size());
	for (const auto &move : moves) {
		destinations.push_back(move.second);
	}
	assetsPanel_.RequestSelectResults(std::move(destinations));

	auto updatedPreferences = preferences_;
	const auto recent = recentScenes_.GetPaths();
	updatedPreferences.recentScenes.assign(recent.begin(), recent.end());
	updatedPreferences.RelocateScenes(moves);
	recentScenes_.Clear();
	for (auto it = updatedPreferences.recentScenes.rbegin();
	     it != updatedPreferences.recentScenes.rend(); ++it) {
		recentScenes_.Add(*it);
	}
	preferences_ = std::move(updatedPreferences);
	SaveEditorSession(true);
	RecordRecovery();
	return true;
}

void EditorScene::DrawAssetRenameErrors() {
	if (!assetRenameError_.empty() &&
	    ui_.BeginChild("AssetRenameErrors", 500.0f, 140.0f)) {
		ImGui::TextWrapped("%s", assetRenameError_.c_str());
	}

	if (!assetRenameError_.empty()) {
		ui_.EndChild();
	}
	if (!assetRenameFailurePath_.empty()) {
		const auto path = PathUtils::ToUtf8(assetRenameFailurePath_);
		if (assetRenameError_.find(path) == std::string::npos) {
			ImGui::TextWrapped("Failed path: %s", path.c_str());
		}
	}
}

void EditorScene::DrawAssetRename() {
	constexpr const char *kTitle = "Rename Asset";

	if (!ImGui::IsPopupOpen(kTitle)) {
		ui_.OpenPopup(kTitle);
	}

	if (!ui_.BeginPopupModal(kTitle)) {
		return;
	}

	std::error_code typeError;
	ui_.InputText(std::filesystem::is_directory(pendingRenamePath_, typeError)
	                  ? "Folder Name"
	                  : "File Name",
	              assetRenameName_);

	DrawAssetRenameErrors();

	bool close = false;

	if (ui_.Button("Rename")) {
		assetRenameFailurePath_.clear();
		try {
			const auto name = PathUtils::FromUtf8(assetRenameName_);

			if (!PathUtils::IsValidFileName(name)) {
				throw std::runtime_error("Enter a single valid file name.");
			}

			const auto target = pendingRenamePath_.parent_path() / name;
			close = name == pendingRenamePath_.filename() ||
			        RelocateAssets({{pendingRenamePath_, target}}, assetRenameError_,
			                       assetRenameFailurePath_);
		} catch (const std::exception &error) {
			assetRenameError_ = error.what();
		}
	}

	ui_.SameLine();

	if (ui_.Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape) || close) {
		ui_.CloseCurrentPopup();
		pendingRenamePath_.clear();
		assetRenameFailurePath_.clear();
		stage_ = DialogStage::IDLE;
	}

	ui_.EndPopup();
}

void EditorScene::UpdateRecoveryDialog() {
	const auto result =
	    recoveryDialog_.Draw(ui_, recovery_, document_.GetFilePath());
	if (result == SceneRecoveryDialog::Result::CLOSED) {
		stage_ = DialogStage::IDLE;
	} else if (result == SceneRecoveryDialog::Result::RESTORE) {
		pendingRecoveryPath_ = recoveryDialog_.GetSelectedPath();
		stage_ = DialogStage::IDLE;
		StartAction(EditorAction::RESTORE_RECOVERY);
	} else if (result == SceneRecoveryDialog::Result::OPEN_PROJECT) {
		stage_ = DialogStage::IDLE;
		StartAction(EditorAction::OPEN_RECOVERY_PROJECT);
	}
}

void EditorScene::UpdateConfirmSaveDialog() {
	const auto result = saveChangesDialog_.Draw(ui_);

	switch (result) {
	case SaveChangesResult::SAVE:
		StartSave(false);
		break;

	case SaveChangesResult::DISCARD:
		ExecutePendingAction();
		break;

	case SaveChangesResult::CANCEL:
		CancelPendingAction();
		break;

	case SaveChangesResult::NONE:
		break;
	}
}

void EditorScene::UpdateProjectDialog() {
	const auto result = projectDialog_.Draw(ui_);

	if (result == FileDialogResult::CANCELLED) {
		missingRecentProject_.clear();
		stage_ = DialogStage::IDLE;
		if (std::exchange(startupProjectPicker_, false) && recovery_.IsReady()) {
			ShowRecovery(true);
		}
	} else if (result == FileDialogResult::ACCEPTED) {
		const bool creating = stage_ == DialogStage::CREATE_PROJECT;
		const auto &current = project_.GetRoot();
		if (!creating && !current.empty() &&
		    PathUtils::IsSameFile(current, projectDialog_.GetSelectedPath())) {
			missingRecentProject_.clear();
			stage_ = DialogStage::IDLE;
			return;
		}
		pendingAction_ = creating ? EditorAction::NEW_PROJECT : EditorAction::OPEN_PROJECT;
		ConfirmSceneChanges();
	}
}

void EditorScene::UpdateOpenSceneDialog() {
	const auto result = openSceneDialog_.Draw(ui_);

	if (result == FileDialogResult::CANCELLED) {
		locatedScenePreviousPath_.clear();
		stage_ = DialogStage::IDLE;
		return;
	}

	if (result == FileDialogResult::ACCEPTED) {
		const auto &selected = openSceneDialog_.GetSelectedPath();
		const bool locating = !locatedScenePreviousPath_.empty();
		if (locating && !project_.CanUseAsStartupScene(selected)) {
			openSceneDialog_.RetrySelection(
			    "Choose a saved scene in the project's scenes folder.", selected);
			return;
		}

		const auto &current = document_.GetFilePath();
		if (!current.empty() && PathUtils::IsSameFile(selected, current)) {
			locatedScenePreviousPath_.clear();
			stage_ = DialogStage::IDLE;
			if (locating && !failedRestoredScene_.empty() &&
			    project_.CanUseAsStartupScene(current)) {
				FinishEdit();
				auto previous = std::exchange(failedRestoredScene_, {});
				SaveEditorSession();
				const auto saved = preferences_.LastProjectScene(project_.GetRoot());
				if (saved.empty() || !PathUtils::IsSameFile(saved, document_.GetFilePath())) {
					failedRestoredScene_ = std::move(previous);
					ShowError("Could not save the scene to resume next time.");
				}
			}
			return;
		}

		pendingAction_ = EditorAction::OPEN;
		ConfirmSceneChanges();
	}
}

void EditorScene::UpdateSaveSceneDialog() {
	const bool retryingSave = stage_ == DialogStage::SAVE_FILE_AFTER_ERROR;
	const auto result = fileDialog_.Draw(ui_);

	if (result == FileDialogResult::CANCELLED) {
		if (retryingSave) {
			errorOpenRequested_ = true;
			stage_ = DialogStage::ERROR;
		} else {
			// 通常の保存先選択を取り消した場合は、NewやExitも取り消す。
			CancelPendingAction();
		}
		return;
	}

	if (result == FileDialogResult::ACCEPTED) {
		SaveSceneAsSelected(retryingSave);
	}
}

void EditorScene::UpdateReloadSceneDialog() {
	const bool fromConflict = stage_ == DialogStage::CONFIRM_CONFLICT_RELOAD;
	const auto result = sceneReloadDialog_.Draw(ui_);

	if (result == SceneReloadResult::CANCELLED) {
		errorOpenRequested_ = fromConflict;
		stage_ = fromConflict ? DialogStage::ERROR : DialogStage::IDLE;
	} else if (result == SceneReloadResult::RELOAD) {
		ReloadScene();
	} else if (result == SceneReloadResult::SAVE_COPY_AND_RELOAD) {
		StartSaveCopyAndReload(fromConflict);
	}
}

void EditorScene::UpdateSaveCopyAndReloadDialog() {
	const bool fromSaveError = stage_ == DialogStage::SAVE_CONFLICT_COPY_AND_RELOAD;
	const auto result = fileDialog_.Draw(ui_);

	if (result == FileDialogResult::CANCELLED) {
		if (fromSaveError) {
			errorOpenRequested_ = true;
			stage_ = DialogStage::ERROR;
		} else {
			stage_ = DialogStage::IDLE;
			StartAction(EditorAction::RELOAD_SCENE);
		}
	} else if (result == FileDialogResult::ACCEPTED) {
		if (document_.SaveCopy(fileDialog_.GetSelectedPath())) {
			const auto &copy = fileDialog_.GetSelectedPath();
			recentScenes_.Add(copy);
			SaveEditorSession(false, copy);
			assets_.Refresh();
			stage_ = DialogStage::IDLE;
			ReloadScene(copy);
		} else {
			fileDialog_.RetrySelection(document_.GetError(), fileDialog_.GetSelectedPath());
		}
	}
}

void EditorScene::UpdateSelectAssetFolderDialog() {
	const auto result = fileDialog_.Draw(ui_);

	if (result == FileDialogResult::CANCELLED) {
		stage_ = DialogStage::IDLE;
	} else if (result == FileDialogResult::ACCEPTED) {
		try {
			AssetDatabase candidate(fileDialog_.GetSelectedPath());

			if (!candidate.Refresh()) {
				throw std::runtime_error(candidate.GetError());
			}

			auto sources = assetSources_;
			sources.Select(candidate.GetRootDirectory());
			assets_ = std::move(candidate);
			assetSources_ = std::move(sources);
			assetsPanel_.Clear();
			assetsPanel_.RequestOpenDirectory({});
			stage_ = DialogStage::IDLE;
		} catch (const std::exception &error) {
			Logger::Error(
			    std::format("EditorScene::AssetsFolder: {}", error.what()));
			fileDialog_.RetrySelection("The current Assets folder was kept: " +
			                           std::string(error.what()));
		}
	}
}

void EditorScene::UpdateAnimationClipDialog() {
	const auto result = animationClipEditor_.Draw(ui_);
	if (result == AnimationClipEditor::Result::SAVED) {
		stage_ = DialogStage::IDLE;
		assets_.Refresh();
		assetsPanel_.RequestReveal(animationClipEditor_.GetSavedPath());
		sceneCheckPanel_.RequestRecheckIfOpen();
	} else if (result == AnimationClipEditor::Result::CANCELLED) {
		stage_ = DialogStage::IDLE;
	}
}

void EditorScene::UpdateScriptDialog() {
	const bool fromExport = stage_ == DialogStage::EDIT_EXPORT_SCRIPT;
	const bool fromSceneCheck = stage_ == DialogStage::EDIT_SCENE_CHECK_SCRIPT;
	const bool fromPlayError = stage_ == DialogStage::EDIT_PLAY_ERROR_SCRIPT;
	const auto result = scriptEditorDialog_.Draw(ui_);
	const bool saved = result == ScriptEditorDialog::Result::SAVED;
	if (saved) {
		sceneCheckPanel_.RequestRecheckIfOpen();
	}

	if (fromExport && result != ScriptEditorDialog::Result::NONE) {
		std::string error;
		if (result == ScriptEditorDialog::Result::SAVED) {
			if (!assets_.Refresh())
				error = assets_.GetError();
			CheckGameExport(true);
		}
		exportDialog_.Reopen(std::move(error));
		stage_ = DialogStage::EXPORT_GAME;
		return;
	}

	if (saved) {
		stage_ = DialogStage::IDLE;
		if (fromSceneCheck) {
			sceneCheckPanel_.Show();
		}
		const auto &savedScript = scriptEditorDialog_.GetSavedPath();
		assets_.Refresh();
		assetsPanel_.RequestReveal(savedScript);
	} else if (result == ScriptEditorDialog::Result::CANCELLED) {
		if (fromPlayError) {
			errorOpenRequested_ = true;
			stage_ = DialogStage::ERROR;
		} else {
			stage_ = DialogStage::IDLE;
		}
	}
}

void EditorScene::UpdateCreatePrefabDialog() {
	const auto result = prefabCreateDialog_.Draw(ui_);

	if (result == PrefabCreateResult::ACCEPTED) {
		stage_ = DialogStage::IDLE;

		assets_.Refresh();
		assetsPanel_.RequestReveal(prefabCreateDialog_.GetCreatedPath());
	} else if (result == PrefabCreateResult::CANCELLED) {
		stage_ = DialogStage::IDLE;
	}
}

void EditorScene::UpdateImportSceneDialog() {
	const auto result = sceneImportDialog_.Draw(ui_, document_.GetScene());

	if (result == SceneImportResult::ACCEPTED) {
		SaveEditorSession();
		document_.SetUntitled();
		OnUntitledSceneCreated();
		stage_ = DialogStage::IDLE;

		assetsPanel_.RequestOpenDirectory(sceneImportDialog_.GetCreatedDirectory());
		if (!assets_.Refresh()) {
			ShowError(
			    "The scene was imported, but Assets could not refresh: " +
			    assets_.GetError());
		}
	} else if (result == SceneImportResult::CANCELLED) {
		stage_ = DialogStage::IDLE;
	}
}

void EditorScene::UpdateImportAssetDialog() {
	const auto result = assetImportDialog_.Draw(ui_, models_);

	if (result == AssetImportResult::ACCEPTED) {
		stage_ = DialogStage::IDLE;

		assets_.Refresh();
		assetsPanel_.RequestReveal(assetImportDialog_.GetImportedPath());
	} else if (result == AssetImportResult::CANCELLED) {
		stage_ = DialogStage::IDLE;
	}
}

void EditorScene::UpdateExportResultDialog() {
	const auto result = exportResultDialog_.Draw(ui_, project_.GetRoot());
	if (result != GameExportResultAction::NONE) {
		stage_ = DialogStage::IDLE;
		if (result == GameExportResultAction::OPEN_SOURCE_SCENE) {
			const auto &source = exportResultDialog_.GetRequestedSourceScene();
			const auto object = exportResultDialog_.GetRequestedSourceObject();
			if (document_.GetFilePath().empty() ||
			    !PathUtils::IsSameFile(source, document_.GetFilePath())) {
				pendingOpenPath_ = source;
				StartAction(EditorAction::OPEN_EXPORTED_SOURCE_SCENE, object);
			} else {
				if (document_.GetScene().Contains(object)) {
					RevealReferenceObject(object);
				}
			}
		}
	}
}

void EditorScene::UpdateSelectGameExportDialog() {
	const auto result = fileDialog_.Draw(ui_);
	if (result == FileDialogResult::CANCELLED) {
		stage_ = DialogStage::IDLE;
	} else if (result == FileDialogResult::ACCEPTED &&
	           !OpenGameExport(fileDialog_.GetSelectedPath())) {
		fileDialog_.RetrySelection(std::format(
		                               "{}\n{}",
		                               PathUtils::ToUtf8(fileDialog_.GetSelectedPath()),
		                               FileDialog::GameExportOpenProblem(fileDialog_.GetSelectedPath())));
	}
}

void EditorScene::UpdateStartupSceneDialog() {
	const bool fromExport = stage_ == DialogStage::SELECT_EXPORT_STARTUP_SCENE;
	const bool fromFailure = stage_ == DialogStage::SELECT_FAILED_STARTUP_SCENE;
	const auto result = fileDialog_.Draw(ui_);
	if (result == FileDialogResult::NONE) {
		return;
	}
	if (result == FileDialogResult::ACCEPTED) {
		std::string error;
		if (!SetStartupScene(fileDialog_.GetSelectedPath(), error)) {
			fileDialog_.RetrySelection(std::move(error), fileDialog_.GetSelectedPath());
			return;
		}
		if (fromExport) {
			const auto startup = project_.GetStartupScene();
			exportDialog_.UpdateStartupScene(
			    startup, UsesEditingSceneForStartup(startup) && document_.IsModified());
			CheckGameExport();
		}
	}
	stage_ = DialogStage::IDLE;
	if (fromExport) {
		exportDialog_.Reopen();
		stage_ = DialogStage::EXPORT_GAME;
	} else if (fromFailure) {
		if (result == FileDialogResult::CANCELLED) {
			errorOpenRequested_ = true;
			stage_ = DialogStage::ERROR;
		} else if (errorLoadingPlayScene_) {
			// カメラIDは元のシーン内の指定なので、差し替え先では通常選択を使う。
			const auto path = project_.GetStartupScene();
			const auto camera =
			    playFailureReplay_ && playFailureReplay_->logId == errorPlayLogId_ &&
			            PathUtils::IsSameFile(path, errorScenePath_)
			        ? playFailureReplay_->camera
			        : SceneObjectId{0};
			StartPlay(path, camera, true);
		} else {
			pendingOpenPath_ = project_.GetStartupScene();
			StartAction(EditorAction::OPEN_PATH);
		}
	}
}

void EditorScene::UpdateSceneSettingsDialog() {
	constexpr const char *kTitle = "Scene Settings";

	if (sceneSettingsOpenRequested_) {
		ui_.OpenPopup(kTitle);
		sceneSettingsOpenRequested_ = false;
	}

	if (ui_.BeginPopupModal(kTitle)) {
		ImGui::Checkbox("Override Project Ambient Light", &sceneAmbientOverride_);

		if (sceneAmbientOverride_) {
			ImGui::SliderFloat("Ambient Light", &sceneAmbientDraft_, 0.0f, 1.0f,
			                   "%.2f", ImGuiSliderFlags_AlwaysClamp);
		} else {
			ImGui::SetItemTooltip("Using project ambient light: %.2f",
			                      exportConfig_.lighting.ambient);
		}

		bool applied = false;
		const auto &scene = document_.GetScene();
		const auto &currentLighting = scene.GetLighting();
		const bool settingsChanged = sceneAmbientOverride_ != currentLighting.has_value() ||
		    (sceneAmbientOverride_ && currentLighting && sceneAmbientDraft_ != currentLighting->ambient);
		if (settingsChanged) {
			if (ui_.Button("Apply")) {
				auto lighting = currentLighting;
				if (sceneAmbientOverride_) {
					if (!lighting)
						lighting = exportConfig_.lighting;
					lighting->ambient = sceneAmbientDraft_;
				} else {
					lighting.reset();
				}
				applied = document_.GetHistory().SetSceneLighting(lighting);
			}
			ui_.SameLine();
		}

		if (ui_.Button(settingsChanged ? "Cancel" : "Close") || applied) {
			ui_.CloseCurrentPopup();
			stage_ = DialogStage::IDLE;
		}

		ui_.EndPopup();
	}
}

void EditorScene::UpdateGameSettingsDialog() {
	const auto result = gameSettingsDialog_.Draw(ui_);

	if (result == GameSettingsResult::ACCEPTED) {
		const auto &settings = gameSettingsDialog_.GetConfig();
		std::string error;

		if (!project_.GetRoot().empty() &&
		    !project_.Save(settings, project_.GetStartupScene(), error)) {
			gameSettingsDialog_.Reopen(
			    "Could not save Game Settings: " + error + "\n" +
			    PathUtils::ToUtf8(project_.GetRoot() / L"project.json"));
			return;
		}

		exportConfig_ = settings;
		sceneCheckPanel_.RequestRecheckIfOpen();
	}

	if (result != GameSettingsResult::NONE)
		stage_ = DialogStage::IDLE;
}

void EditorScene::SaveGameExportDialogDraft(GameExportResult result) {
	const auto &root = project_.GetRoot();
	if (result != GameExportResult::NONE) {
		bool changed = false;
		if (auto draft = exportDialog_.GetDraft()) {
			preferences_.gameExportDrafts.insert_or_assign(root, std::move(*draft));
			changed = true;
		} else if (result == GameExportResult::CANCELLED) {
			changed = preferences_.gameExportDrafts.erase(root) != 0;
		}
		if (changed && canSavePreferences_ && !preferences_.Save()) {
			consolePanel_.Show();
		}
	}
}

void EditorScene::OpenGameExportDialogIssue(GameExportResult result) {
	const auto &issue = exportDialog_.GetSelectedIssue();
	const bool source = result == GameExportResult::OPEN_TRANSITION_SOURCE;
	const auto &scenePath = source ? issue.transitionScenePath : issue.scenePath;
	const auto object = source ? issue.transitionObjectId : issue.objectId;
	const auto &current = document_.GetFilePath();
	if (scenePath.empty() ||
	    (!current.empty() && PathUtils::IsSameFile(current, scenePath))) {
		stage_ = DialogStage::IDLE;
		RevealGameExportObject(object);
	} else if (playMode_.IsPlaying()) {
		exportDialog_.Reopen("Stop Play before opening the referenced scene.");
	} else {
		stage_ = DialogStage::IDLE;
		pendingOpenPath_ = scenePath;
		StartAction(EditorAction::OPEN_EXPORT_ISSUE, object);
	}
}

void EditorScene::UpdateGameExportDialog() {
	const bool hasUnsavedLinkedScene =
	    document_.IsModified() && !document_.GetFilePath().empty() &&
	    !UsesEditingSceneForStartup(project_.GetStartupScene());
	const auto result = exportDialog_.Draw(ui_, hasUnsavedLinkedScene);
	SaveGameExportDialogDraft(result);

	if (result == GameExportResult::CANCELLED) {
		stage_ = DialogStage::IDLE;
		return;
	}
	if (result == GameExportResult::CHOOSE_STARTUP_SCENE) {
		BrowseStartupScene();
		stage_ = DialogStage::SELECT_EXPORT_STARTUP_SCENE;
		return;
	}

	if (result == GameExportResult::OPEN_ISSUE ||
	    result == GameExportResult::OPEN_TRANSITION_SOURCE) {
		OpenGameExportDialogIssue(result);

		return;
	}
	if (result == GameExportResult::EDIT_ISSUE_SCRIPT) {
		const auto &issue = exportDialog_.GetSelectedIssue();
		std::string error;
		if (scriptEditorDialog_.ShowEdit(issue.scriptPath, error, issue.message,
		                                 issue.scriptDiagnosticPath)) {
			stage_ = DialogStage::EDIT_EXPORT_SCRIPT;
		} else {
			exportDialog_.Reopen("Could not open the script: " + error);
		}
		return;
	}
	if (result == GameExportResult::ACCEPTED) {
		stage_ = DialogStage::IDLE;
		StartAction(EditorAction::WRITE_GAME_EXPORT);
		return;
	}
	if (result == GameExportResult::CHECK) {
		CheckGameExport(true);
	}
}

void EditorScene::DrawErrorDetails() {
	ui_.Text(errorMessage_);
	if (sceneSaveFailure_ != SceneSaveFailure::NONE && !document_.GetFilePath().empty()) {
		ImGui::TextWrapped("Save path: %s",
		                   PathUtils::ToUtf8(document_.GetFilePath()).c_str());
	}
	if (!errorPlayModelFile_.empty()) {
		ImGui::TextWrapped("Model: %s", PathUtils::ToUtf8(errorPlayModelFile_).c_str());
	}
	if (errorTestSave_ && !errorTestSave_->empty()) {
		ImGui::TextWrapped("Test save: %s", PathUtils::ToUtf8(*errorTestSave_).c_str());
	}
}

void EditorScene::DrawErrorDismissal() {
	const bool canShowPlayLog = errorPlayLogId_ != 0;
	const bool showPlayError = canShowPlayLog && ui_.Button("Show in Console");
	if (canShowPlayLog) {
		ui_.SameLine();
	}
	if (ui_.Button(failedSceneOpen_.fromSceneCheck ? "Back to Scene Check" : "OK") ||
	    showPlayError) {
		if (showPlayError) {
			consolePanel_.ShowPlayError(errorPlayLogId_);
		}
		ui_.CloseCurrentPopup();
		errorObjectId_ = 0;
		failedAssetMoves_.clear();
		CancelPendingAction();
		if (std::exchange(failedSceneOpen_.fromSceneCheck, false)) {
			sceneCheckPanel_.Show();
		}
	}
}

bool EditorScene::TryChooseStartupSceneAfterError() {
	const auto startup = project_.GetStartupScene();
	const auto &failedStartupCandidate =
	    errorLoadingPlayScene_ ? errorScenePath_ : failedSceneOpen_.path;
	if (!startup.empty() && !failedStartupCandidate.empty() &&
	    PathUtils::IsSameFile(startup, failedStartupCandidate) &&
	    !playMode_.IsPlaying()) {
		if (ui_.Button(errorLoadingPlayScene_ ? "Choose Startup Scene and Retry Play..."
		                                     : "Choose Startup Scene and Open...")) {
			ui_.CloseCurrentPopup();
			ui_.EndPopup();
			BrowseStartupScene();
			stage_ = DialogStage::SELECT_FAILED_STARTUP_SCENE;
			return true;
		}
	}
	return false;
}

bool EditorScene::TryOpenSceneAfterError() {
	if (!failedSceneOpen_.path.empty()) {
		ImGui::TextWrapped("Scene: %s", PathUtils::ToUtf8(failedSceneOpen_.path).c_str());
		if (const auto &backup = failedSceneOpen_.reloadBackup; backup && !backup->empty()) {
			if (ui_.Button("Open Saved Copy")) {
				pendingOpenPath_ = *backup;
				ui_.CloseCurrentPopup();
				ui_.EndPopup();
				stage_ = DialogStage::IDLE;
				StartAction(EditorAction::OPEN_PATH);
				return true;
			}
			ImGui::SetItemTooltip("%s", PathUtils::ToUtf8(*backup).c_str());
			ui_.SameLine();
		}
		if (!failedRestoredScene_.empty() && failedSceneOpen_.path == failedRestoredScene_) {
			if (ui_.Button("Locate Last Edited Scene...")) {
				ui_.CloseCurrentPopup();
				ui_.EndPopup();
				stage_ = DialogStage::IDLE;
				StartAction(EditorAction::BROWSE_LAST_EDITED_SCENE);
				return true;
			}
			ui_.SameLine();
		}
		if (ui_.Button(failedSceneOpen_.reloadBackup ? "Retry Reload" : "Retry Open Scene")) {
			auto failed = std::exchange(failedSceneOpen_, {});
			ui_.CloseCurrentPopup();
			ui_.EndPopup();
			stage_ = DialogStage::IDLE;
			if (failed.reloadBackup) {
				ReloadScene(*failed.reloadBackup);
			} else {
				pendingOpenPath_ = std::move(failed.path);
				const auto retry = failed.fromSceneCheck
				                       ? EditorAction::OPEN_SCENE_CHECK_REFERENCE
				                       : EditorAction::OPEN_PATH;
				StartAction(retry, failed.objectId);
			}
			return true;
		}
		ui_.SameLine();
	}
	return false;
}

bool EditorScene::TryOpenPlaySceneAfterError(bool consoleCanRevealObject) {
	if (!errorScenePath_.empty()) {
		const auto path = PathUtils::ToUtf8(errorScenePath_);
		if (errorMessage_.find(path) == std::string::npos) {
			ImGui::TextWrapped("Play scene: %s", path.c_str());
		}
		std::error_code status;
		if (!consoleCanRevealObject && std::filesystem::is_regular_file(errorScenePath_, status)) {
			const bool playing = playMode_.IsPlaying();
			if (ui_.Button(playing ? "Stop and Open Play Scene" : "Open Play Scene")) {
				pendingOpenPath_ = std::move(errorScenePath_);
				const auto object =
				    std::exchange(errorObjectId_, SceneObjectId{0});
				ui_.CloseCurrentPopup();
				ui_.EndPopup();
				if (playing) {
					playMode_.Stop();
					ClearPlaySelection();
				}
				stage_ = DialogStage::IDLE;
				StartAction(EditorAction::OPEN_PATH, object);
				return true;
			}
			ui_.SameLine();
		}
	}
	return false;
}

bool EditorScene::TryRetryAssetMoveAfterError() {
	if (!failedAssetMoves_.empty()) {
		if (!assetMoveFailurePath_.empty()) {
			const auto path = PathUtils::ToUtf8(assetMoveFailurePath_);
			if (errorMessage_.find(path) == std::string::npos) {
				ImGui::TextWrapped("Failed path: %s", path.c_str());
			}
		}
		ImGui::TextWrapped("Destination folder: %s",
		    PathUtils::ToUtf8(failedAssetMoves_.front().second.parent_path()).c_str());
		const bool useAvailableNames =
		    assetMoveNameConflict_ && ui_.Button("Retry with Available Names");
		if (assetMoveNameConflict_) {
			ImGui::SetItemTooltip("Add a suffix to conflicting names and retry the move.");
			ui_.SameLine();
		}
		if (useAvailableNames) {
			std::string error;
			assetMoveFailurePath_.clear();
			const auto moves = AssetUsage::FindAvailableMoveDestinations(failedAssetMoves_, error);
			if (!moves.empty() && RelocateAssets(
			        moves, error, assetMoveFailurePath_, &assetMoveNameConflict_)) {
				if (failedAssetMoveWasCutPaste_) {
					assetsPanel_.FinishPaste();
				}
				failedAssetMoves_.clear();
				ui_.CloseCurrentPopup();
				ui_.EndPopup();
				stage_ = DialogStage::IDLE;
				return true;
			}
			errorMessage_ = std::move(error);
			errorActionMessage_.clear();
		}
	}
	return false;
}

bool EditorScene::TrySaveOrReloadAfterError() {
	if (sceneSaveFailure_ != SceneSaveFailure::NONE) {
		if (pendingAction_ != EditorAction::NONE) {
			if (ui_.Button("Retry Save and Continue")) {
				ui_.CloseCurrentPopup();
				ui_.EndPopup();
				stage_ = DialogStage::IDLE;
				StartSave(false);
				return true;
			}
			if (sceneSaveFailure_ == SceneSaveFailure::CONFLICT) {
				ImGui::SetItemTooltip(
				    "Retry after restoring the file to the version opened in the editor.");
			}
			ui_.SameLine();
		}
		if (ui_.Button(pendingAction_ == EditorAction::NONE
		                   ? "Save As..."
		                   : "Save As and Continue...")) {
			try {
				fileDialog_.Show(FileDialogMode::SAVE_NEW, GetSceneCopyPath());
				ui_.CloseCurrentPopup();
				ui_.EndPopup();
				stage_ = DialogStage::SAVE_FILE_AFTER_ERROR;
				return true;
			} catch (const std::exception &error) {
				errorActionMessage_ = error.what();
			}
		}
		ui_.SameLine();
	}

	if (sceneSaveFailure_ == SceneSaveFailure::CONFLICT &&
	    pendingAction_ != EditorAction::NONE) {
		if (ui_.Button("Reload Scene and Continue...")) {
			sceneReloadDialog_.Show(
			    PathUtils::ToUtf8(document_.GetFilePath()), document_.IsModified(),
			    document_.GetHistory().GetStateCount() > 1, true);
			ui_.CloseCurrentPopup();
			ui_.EndPopup();
			stage_ = DialogStage::CONFIRM_CONFLICT_RELOAD;
			return true;
		}
		ui_.SameLine();
	}
	return false;
}

bool EditorScene::TryEditScriptAfterError(bool hasConsoleReplay) {
	if (!errorScriptPath_.empty() &&
	    !(hasConsoleReplay && PathUtils::HasExtension(errorScriptPath_, ".lua"))) {
		if (ui_.Button(playMode_.IsPlaying() ? "Stop and Edit Script" : "Edit Script")) {
			std::string error;
			if (scriptEditorDialog_.ShowEdit(errorScriptPath_, error,
			                                 errorMessage_)) {
				ui_.CloseCurrentPopup();
				if (errorPlayLogId_ != 0) {
					if (playMode_.IsPlaying()) {
						playMode_.Stop();
						ClearPlaySelection();
					}
					stage_ = DialogStage::EDIT_PLAY_ERROR_SCRIPT;
				} else {
					stage_ = DialogStage::EDIT_SCRIPT;
				}
				ui_.EndPopup();
				return true;
			}
			errorActionMessage_ = "Could not open the script: " + error;
		}
		ui_.SameLine();
	}
	return false;
}

bool EditorScene::TryRevealObjectAfterError(bool consoleCanRevealObject) {
	if (!consoleCanRevealObject && errorScenePath_.empty() &&
	    document_.GetScene().Contains(errorObjectId_)) {
		const bool playing = playMode_.IsPlaying();
		if (ui_.Button(playing ? "Stop and Show Object" : "Show Object")) {
			try {
				if (playing) {
					playMode_.Stop();
					ClearPlaySelection();
				}
				FinishEdit();
				const auto object = std::exchange(errorObjectId_, SceneObjectId{0});
				ui_.CloseCurrentPopup();
				stage_ = DialogStage::IDLE;
				RevealReferenceObject(object);
				ui_.EndPopup();
				return true;
			} catch (const std::exception &error) {
				Logger::Error(std::format(
				    "EditorScene::ShowErrorObject: {}", error.what()));
				errorMessage_ = "Could not select the object. See the "
				                "log for details.";
			}
		}

		ui_.SameLine();
	}
	return false;
}

void EditorScene::UpdateErrorDialog() {
	constexpr const char *kTitle = "Operation failed###SceneOperationError";

	if (errorOpenRequested_) {
		ui_.OpenPopup(kTitle);
		errorOpenRequested_ = false;
	}

	if (ui_.BeginPopupModal(kTitle)) {
		DrawErrorDetails();

		if (TryChooseStartupSceneAfterError()) {
			return;
		}

		if (TryOpenSceneAfterError()) {
			return;
		}

		const auto *consoleReplay =
		    !playMode_.IsPlaying() && playFailureReplay_ &&
		            playFailureReplay_->logId == errorPlayLogId_
		        ? &*playFailureReplay_
		        : nullptr;
		const bool consoleCanRevealObject =
		    consoleReplay && consoleReplay->failedScene.has_value();

		if (TryOpenPlaySceneAfterError(consoleCanRevealObject)) {
			return;
		}

		if (TryRetryAssetMoveAfterError()) {
			return;
		}

		if (TrySaveOrReloadAfterError()) {
			return;
		}

		if (!errorActionMessage_.empty()) {
			ImGui::TextWrapped("%s", errorActionMessage_.c_str());
		}

		if (TryEditScriptAfterError(consoleReplay != nullptr)) {
			return;
		}

		if (TryRevealObjectAfterError(consoleCanRevealObject)) {
			return;
		}

		DrawErrorDismissal();

		ui_.EndPopup();
	}
}

bool EditorScene::UpdateAssetDialogs() {
	switch (stage_) {
	case DialogStage::RECYCLE_ASSET:
	case DialogStage::ASSET_REFERENCES:
		DrawAssetReferences(stage_ == DialogStage::RECYCLE_ASSET);
		return true;

	case DialogStage::RENAME_ASSET:
		DrawAssetRename();
		return true;

	case DialogStage::SELECT_ASSET_FOLDER:
		UpdateSelectAssetFolderDialog();
		return true;

	case DialogStage::EDIT_ANIMATION_CLIP:
		UpdateAnimationClipDialog();
		return true;

	case DialogStage::EDIT_SCRIPT:
	case DialogStage::EDIT_SCENE_CHECK_SCRIPT:
	case DialogStage::EDIT_PLAY_ERROR_SCRIPT:
	case DialogStage::EDIT_EXPORT_SCRIPT:
		UpdateScriptDialog();
		return true;

	case DialogStage::CREATE_PREFAB:
		UpdateCreatePrefabDialog();
		return true;

	case DialogStage::IMPORT_ASSET:
		UpdateImportAssetDialog();
		return true;
	default:
		return false;
	}
}

bool EditorScene::UpdateSceneFileDialogs() {
	switch (stage_) {
	case DialogStage::CONFIRM_SAVE:
		UpdateConfirmSaveDialog();
		return true;

	case DialogStage::OPEN_FILE:
		UpdateOpenSceneDialog();
		return true;

	case DialogStage::SAVE_FILE:
	case DialogStage::SAVE_FILE_AFTER_ERROR:
		UpdateSaveSceneDialog();
		return true;

	case DialogStage::CONFIRM_RELOAD:
	case DialogStage::CONFIRM_CONFLICT_RELOAD:
		UpdateReloadSceneDialog();
		return true;

	case DialogStage::SAVE_COPY_AND_RELOAD:
	case DialogStage::SAVE_CONFLICT_COPY_AND_RELOAD:
		UpdateSaveCopyAndReloadDialog();
		return true;

	case DialogStage::IMPORT_SCENE:
		UpdateImportSceneDialog();
		return true;
	default:
		return false;
	}
}

bool EditorScene::UpdateProjectAndExportDialogs() {
	switch (stage_) {
	case DialogStage::CREATE_PROJECT:
	case DialogStage::OPEN_PROJECT:
		UpdateProjectDialog();
		return true;

	case DialogStage::SELECT_STARTUP_SCENE:
	case DialogStage::SELECT_FAILED_STARTUP_SCENE:
	case DialogStage::SELECT_EXPORT_STARTUP_SCENE:
		UpdateStartupSceneDialog();
		return true;

	case DialogStage::EXPORT_RESULT:
		UpdateExportResultDialog();
		return true;

	case DialogStage::SELECT_GAME_EXPORT:
		UpdateSelectGameExportDialog();
		return true;

	case DialogStage::EXPORT_GAME:
		UpdateGameExportDialog();
		return true;
	default:
		return false;
	}
}

void EditorScene::UpdateSettingsAndRecoveryDialogs() {
	switch (stage_) {
	case DialogStage::RECOVERY:
		UpdateRecoveryDialog();
		return;

	case DialogStage::SCENE_SETTINGS:
		UpdateSceneSettingsDialog();
		return;

	case DialogStage::GAME_SETTINGS:
		UpdateGameSettingsDialog();
		return;

	case DialogStage::ERROR:
		UpdateErrorDialog();
		return;
	default:
		return;
	}
}

void EditorScene::UpdateDialogs() {
	if (stage_ == DialogStage::IDLE ||
	    UpdateAssetDialogs() ||
	    UpdateSceneFileDialogs() ||
	    UpdateProjectAndExportDialogs()) {
		return;
	}
	UpdateSettingsAndRecoveryDialogs();
}

bool EditorScene::UsesEditingSceneForStartup(
    const std::filesystem::path &startup) const {
	const auto &current = document_.GetFilePath();
	return startup.empty() ||
	       (!current.empty() && PathUtils::IsSameFile(startup, current));
}

const Scene *EditorScene::GetStartupSceneForRun(SceneDocument &startup,
                                                bool reportError) {
	const auto path = project_.GetStartupScene();
	if (UsesEditingSceneForStartup(path)) {
		return &document_.GetScene();
	}

	if (!startup.Open(path)) {
		if (reportError) {
			ShowError("Could not load the project startup scene: " +
			          startup.GetError());
		}
		return nullptr;
	}

	return &startup.GetScene();
}

namespace {
bool IsPlayCameraAvailable(const Scene &scene, SceneObjectId id) {
	const auto *object = scene.FindObject(id);
	return object && object->camera && SceneActivity::IsActive(scene, id);
}

bool IsSameEditingScene(const std::filesystem::path &editingPath,
                        const std::filesystem::path &playPath) {
	return !editingPath.empty() && PathUtils::IsSameFile(editingPath, playPath);
}
} // namespace

void EditorScene::StartPlay(const std::filesystem::path &path,
                            SceneObjectId cameraOverride, bool allowCameraFallback,
                            bool skipTestSave) {
	consolePanel_.MarkPlayStart();
	playFailureReplay_.reset();
	frameRequest_ = FrameRequest::NONE;
	FinishEdit();
	sceneViewPanel_.CancelSelection();

	SceneDocument startup;
	const bool usesEditingScene = UsesEditingSceneForStartup(path);
	if (!usesEditingScene && !startup.Open(path)) {
		auto error = "Could not load the play scene: " + PathUtils::ToUtf8(path) +
		             "\n" + startup.GetError();
		ShowError(std::move(error));
		errorScenePath_ = path;
		errorLoadingPlayScene_ = true;
		LogPlayFailure(path, cameraOverride);
		return;
	}

	// 試遊中は定期記録が止まるため、実行前に未保存の編集を記録する。
	RecordRecovery();

	const auto *scene = usesEditingScene ? &document_.GetScene() : &startup.GetScene();
	if (allowCameraFallback && cameraOverride != 0) {
		if (!IsPlayCameraAvailable(*scene, cameraOverride)) {
			Logger::Warning(
			    "The previous Play camera is unavailable. Using normal camera selection.",
			    usesEditingScene ? document_.GetFilePath() : startup.GetFilePath());
			consolePanel_.Show();
			cameraOverride = 0;
		}
	}
	const auto fallback = usesEditingScene ? cameraController_.GetPose()
	                                       : exportConfig_.fallbackCamera;
	std::string error;
	SceneObjectId invalidObject = 0;
	std::optional<std::filesystem::path> failedTestSave;
	std::filesystem::path failedModelFile;
	if (!playMode_.Start(*scene, error, fallback, exportConfig_, &invalidObject,
	                     cameraOverride, &failedTestSave,
	                     &failedModelFile, skipTestSave)) {
		auto scriptPath = SceneScripts::FindFailedScript(*scene, invalidObject, error);
		ShowError(std::move(error), usesEditingScene ? invalidObject : 0,
		          std::move(scriptPath));
		errorTestSave_ = std::move(failedTestSave);
		errorPlayModelFile_ = std::move(failedModelFile);
		const auto &retryPath =
		    usesEditingScene ? document_.GetFilePath() : startup.GetFilePath();
		if (!usesEditingScene) {
			errorScenePath_ = startup.GetFilePath();
			errorMessage_ += "\nPlay scene: " + PathUtils::ToUtf8(errorScenePath_);
			// 開いている編集シーンとIDが重複しても、起動シーンを開いてから選択する。
			errorObjectId_ = scene->Contains(invalidObject) ? invalidObject : 0;
		}
		LogPlayFailure(retryPath, cameraOverride);
		return;
	}

	playUsesEditingScene_ = usesEditingScene;
	playInitialScenePath_ =
	    usesEditingScene ? document_.GetFilePath() : startup.GetFilePath();
	playInitialCameraOverride_ = cameraOverride;
}

void EditorScene::RestartPlay() {
	std::string error;
	consolePanel_.MarkPlayStart();
	playFailureReplay_.reset();

	std::filesystem::path failedScript;
	SceneObjectId invalidObject = 0;
	const auto &retryPath = playInitialScenePath_;
	if (!playMode_.Restart(error, &failedScript, &invalidObject)) {
		const auto &current = document_.GetFilePath();
		const bool isEditingScene = retryPath.empty() ||
		    (!current.empty() && PathUtils::IsSameFile(current, retryPath));
		if (!retryPath.empty()) {
			error += "\nPlay scene: " + PathUtils::ToUtf8(retryPath);
		}
		ShowError(std::move(error), isEditingScene ? invalidObject : 0,
		          std::move(failedScript));
		if (!isEditingScene) {
			errorScenePath_ = retryPath;
			errorObjectId_ = invalidObject;
		}
		LogPlayFailure(retryPath, playInitialCameraOverride_);
	} else {
		SynchronizePlayScene();
	}
}

void EditorScene::ReportPlayUpdateFailure(SceneObjectId invalidObject,
                                          std::uint64_t previousRevision) {
	const auto &reason = playMode_.GetLastUpdateError();
	auto message = reason.empty()
	                   ? "Play stopped because simulation or Game rendering failed."
	                   : "Play stopped: " + reason;
	const auto &session = playMode_.GetSession();
	if (const auto failed = session.GetFailedSceneDestination()) {
		auto path = failed->path;
		auto scriptPath = failed->scriptPath;
		const auto object = failed->objectId;
		const auto &current = document_.GetFilePath();
		const bool isEditingScene = IsSameEditingScene(current, path);
		playMode_.Stop();
		ShowError(std::move(message), isEditingScene ? object : 0,
		          std::move(scriptPath));
		// 到着タグや共有状態を使う遷移を再現できるよう、最初のシーンから試遊する。
		if (!isEditingScene) {
			errorScenePath_ = std::move(path);
			errorObjectId_ = object;
		}
		LogPlayFailure(playInitialScenePath_, playInitialCameraOverride_);
		return;
	}

	const auto *loaded = session.GetLoadedScenePath();
	bool isEditingScene = playUsesEditingScene_ && !loaded;
	auto scenePath = loaded ? *loaded : playInitialScenePath_;
	// 遷移直後の描画・音声エラーでも、到着時の状態を開始シーンから再現する。
	const bool replayFromStart = !loaded || session.GetSceneRevision() != previousRevision;
	const auto replayPath = replayFromStart ? playInitialScenePath_ : scenePath;
	const auto replayCamera = replayFromStart ? playInitialCameraOverride_ : SceneObjectId{0};
	if (!scenePath.empty()) {
		message += "\nPlay scene: " + PathUtils::ToUtf8(scenePath);
		const auto &current = document_.GetFilePath();
		isEditingScene = IsSameEditingScene(current, scenePath);
		if (isEditingScene) {
			scenePath.clear();
		}
	}
	const auto sourceObject =
	    session.HasSourceObject(invalidObject) ? invalidObject : 0;
	auto scriptPath =
	    SceneScripts::FindFailedScript(session.GetScene(), invalidObject, reason);
	playMode_.Stop();
	ShowError(std::move(message), isEditingScene ? sourceObject : 0,
	          std::move(scriptPath));
	errorScenePath_ = std::move(scenePath);
	if (!errorScenePath_.empty()) {
		errorObjectId_ = sourceObject;
	}
	LogPlayFailure(replayPath, replayCamera);
}

void EditorScene::LogPlayFailure(const std::filesystem::path &replayPath,
                                 SceneObjectId cameraOverride) {
	const auto &source = !errorScriptPath_.empty() ? errorScriptPath_
	                     : !errorPlayModelFile_.empty() ? errorPlayModelFile_
	                     : errorTestSave_ && !errorTestSave_->empty() ? *errorTestSave_
	                                                    : errorScenePath_;
	const auto logId = Logger::PlayFailure(errorMessage_, source);
	errorPlayLogId_ = logId;
	const auto &editingPath = document_.GetFilePath();
	const bool followsEditingScene = replayPath.empty() ||
	    (!editingPath.empty() && PathUtils::IsSameFile(replayPath, editingPath));
	auto failedScene = errorScenePath_.empty() ? editingPath : errorScenePath_;
	const bool canReveal = !failedScene.empty() || (followsEditingScene && errorObjectId_ != 0);
	playFailureReplay_ = PlayFailureReplay{
	    logId, followsEditingScene ? editingPath : replayPath,
	    cameraOverride, followsEditingScene, errorScriptPath_,
	    canReveal ? std::optional{std::move(failedScene)} : std::nullopt,
	    errorObjectId_, errorTestSave_.has_value()};
}

void EditorScene::ReopenProjectDialogAfterFailure(
    const std::filesystem::path &folder, std::string error) {
	Logger::Error("Could not reopen project: " + error, folder / L"project.json");
	std::error_code status;
	if (std::filesystem::symlink_status(folder / L"project.json", status)
	        .type() == std::filesystem::file_type::not_found) {
		missingRecentProject_ = folder;
	}
	projectDialog_.Show(FileDialogMode::SELECT_DIRECTORY,
	                 FindExistingDirectory(folder), FileDialogFilter::PROJECT,
	                 "Open Project###FileDialog");
	projectDialog_.RetrySelection(std::move(error), folder);
	if (!missingRecentProject_.empty() &&
	    (preferences_.projectScenes.contains(missingRecentProject_) ||
	     preferences_.gameExportDrafts.contains(missingRecentProject_) ||
	     !preferences_.LastProjectAssetFolder(missingRecentProject_).empty())) {
		projectDialog_.OfferPreviousProjectSession();
	}
	stage_ = DialogStage::OPEN_PROJECT;
}

void EditorScene::ReportProjectSwitchFailure(
    const std::filesystem::path &folder, bool reopenOnFailure,
    const std::filesystem::path &recoverySelection, std::string error) {
	RecordRecovery();
	if (!recoverySelection.empty()) {
		recoveryDialog_.Reopen(std::format("Could not open {}.\n{}",
		                                   PathUtils::ToUtf8(folder), error));
		stage_ = DialogStage::RECOVERY;
	} else if (stage_ == DialogStage::CREATE_PROJECT ||
	    stage_ == DialogStage::OPEN_PROJECT) {
		const auto &retryProject = missingRecentProject_.empty()
		                               ? folder : missingRecentProject_;
		if (retryProject != folder) {
			error = std::format("Could not open {}.\n{}", PathUtils::ToUtf8(folder), error);
		}
		projectDialog_.RetrySelection(std::move(error), retryProject);
	} else if (reopenOnFailure) {
		ReopenProjectDialogAfterFailure(folder, std::move(error));
	} else {
		ShowError(std::move(error));
	}
}

void EditorScene::RefreshProjectSceneList(
    const ProjectDocument &candidate, AssetDatabase &assets) {
	// 素材一覧の検索に失敗しても、シーン選択に使う一覧は独立して読み込む。
	std::string sceneListError;
	if (!assets.RefreshProjectScenes(sceneListError)) {
		Logger::Warning("Could not list project scenes: " + sceneListError,
		                candidate.GetScenesDirectory());
	}
}

bool EditorScene::RestoreProjectScene(
    const ProjectDocument &candidate, bool create, const std::filesystem::path &startup,
    const std::filesystem::path &previousRoot, ProjectSceneRestore &scene) {
	const auto last = create ? std::filesystem::path{}
	                         : preferences_.LastProjectScene(candidate.GetRoot(), &scene.unavailableLast,
	                                                         previousRoot);
	std::filesystem::path previousSceneLocation;
	if (!last.empty()) {
		if (const auto previous = preferences_.projectScenes.find(previousRoot);
		    previous != preferences_.projectScenes.end()) {
			previousSceneLocation = previousRoot / previous->second;
		}
	}
	scene.lastIsStartup = !last.empty() && !startup.empty() &&
	                           PathUtils::IsSameFile(last, startup);
	bool restored = false;
	if (!last.empty() && !scene.lastIsStartup) {
		restored = OpenScene(last, false, true, previousSceneLocation);
		if (!restored) {
			scene.unavailableLast = last;
			scene.lastError = document_.GetError();
		}
	}

	return restored || RestoreProjectStartupScene(startup, last, previousSceneLocation, scene);
}

bool EditorScene::RestoreProjectStartupScene(
    const std::filesystem::path &startup, const std::filesystem::path &last,
    const std::filesystem::path &previousSceneLocation, ProjectSceneRestore &scene) {
	if (!startup.empty() &&
	    !OpenScene(startup, false, true,
	               scene.lastIsStartup ? previousSceneLocation : std::filesystem::path{})) {
		if (scene.lastIsStartup) {
			scene.unavailableLast = last;
		}
		scene.startupError = std::format(
		    "Could not open the project startup scene: {}\n{}\n"
		    "Open or save a scene in the project, then choose "
		    "File > Startup Scene > Choose Startup Scene.",
		    PathUtils::ToUtf8(startup), document_.GetError());
	}

	if (startup.empty() || !scene.startupError.empty()) {
		scene.needsScene = true;
		pendingAction_ = EditorAction::NEW;
		ExecutePendingAction();

		if (stage_ != DialogStage::IDLE) {
			return false;
		}
	}
	return true;
}

bool EditorScene::RemoveMissingRecentProject() {
	const auto missing = std::exchange(missingRecentProject_, std::filesystem::path{});
	std::error_code status;
	return
	    !missing.empty() &&
	    std::filesystem::symlink_status(missing / L"project.json", status)
	            .type() == std::filesystem::file_type::not_found &&
	    std::erase(preferences_.recentProjects, missing) != 0;
}

bool EditorScene::RememberUnavailableProjectScene(
    const ProjectSceneRestore &scene, const std::filesystem::path &startup,
    const std::filesystem::path &previousRoot) {
	bool rememberedUnavailableScene = false;
	if (!scene.unavailableLast.empty() &&
	    (!scene.startupError.empty() || startup.empty() ||
	     !PathUtils::IsSameFile(scene.unavailableLast, startup))) {
		if (const auto previous = preferences_.projectScenes.find(previousRoot);
		    previous != preferences_.projectScenes.end()) {
			rememberedUnavailableScene = preferences_.projectScenes.try_emplace(
			    project_.GetRoot(), previous->second).second;
			if (rememberedUnavailableScene) {
				preferences_.CopySceneViewAndSelection(previousRoot / previous->second,
				                                       scene.unavailableLast);
			}
		}
		failedRestoredScene_ = scene.unavailableLast;
		if (!scene.lastIsStartup) {
			auto message = "Could not restore the last edited scene: " +
			               PathUtils::ToUtf8(scene.unavailableLast);
			if (!scene.lastError.empty()) {
				message += "\n" + scene.lastError;
			}
			message += scene.needsScene
			               ? "\nOpened an untitled scene."
			               : "\nOpened the startup scene: " + PathUtils::ToUtf8(startup);
			Logger::Warning(message, scene.unavailableLast);
			consolePanel_.Show();
		}
	}
	return rememberedUnavailableScene;
}

bool EditorScene::CopyMovedProjectSceneStates(
    const std::filesystem::path &previousProjectRoot) {
	bool copiedSceneStates = false;
	if (!previousProjectRoot.empty()) {
		recentScenes_.FollowProjectMove(previousProjectRoot, project_.GetRoot());
		const auto &path = document_.GetFilePath();
		const auto hasState = [&] {
			return preferences_.FindSceneView(path) ||
			       !preferences_.LastSceneSelection(path).empty();
		};
		const bool hadState = hasState();
		copiedSceneStates = preferences_.CopyProjectSceneStates(
		    previousProjectRoot, project_.GetRoot());
		if (copiedSceneStates && !hadState && hasState()) {
			RestoreSceneViewAndSelection(path);
		}
	}
	return copiedSceneStates;
}

void EditorScene::RestoreProjectRecovery(
    const std::filesystem::path &recoverySelection) {
	if (!recoverySelection.empty()) {
		ShowRecovery();
		if (!recoveryDialog_.Select(recoverySelection)) {
			recoveryDialog_.Reopen("The selected recovery is no longer available. "
			                      "Choose a recovery from the list.");
		}
	} else if (recovery_.IsReady()) {
		ShowRecovery(true);
	}
}

void EditorScene::FinishProjectSwitch(
    bool create, bool assetsReady, const std::filesystem::path &recoverySelection,
    const std::filesystem::path &startup, ProjectSceneRestore &scene) {
	if (!assetsReady) {
		Logger::Warning("Project opened, but the Assets list could not be loaded. "
		                "Use Retry Refresh in Assets to try again.\n" + assets_.GetError(),
		                assetSources_.GetDirectory());
		consolePanel_.Show();
	}
	if (!scene.startupError.empty()) {
		Logger::Warning(scene.startupError, startup);
		consolePanel_.Show();
	}
	RestoreProjectRecovery(recoverySelection);
	if (!create && scene.needsScene && stage_ == DialogStage::IDLE) {
		if (!scene.startupError.empty()) {
			ShowError(std::move(scene.startupError));
			failedSceneOpen_.path = startup;
		} else if (!assets_.GetSceneTargets().empty()) {
			StartAction(EditorAction::OPEN);
		}
	}
}

void EditorScene::SwitchProject(const std::filesystem::path &folder,
                                bool create, bool reopenOnFailure,
                                const std::filesystem::path &recoverySelection) {
	try {
		ProjectDocument candidate;
		std::string error;

		if (!(create ? candidate.Create(folder, error)
		             : candidate.Open(folder, error))) {
			ReportProjectSwitchFailure(folder, reopenOnFailure, recoverySelection, std::move(error));
			return;
		}

		AssetDatabase assets(candidate.GetAssetsDirectory(),
		                     candidate.GetScenesDirectory());

		const bool assetsReady = assets.Refresh();
		if (!assetsReady) {
			if (create) {
				ReportProjectSwitchFailure(folder, reopenOnFailure, recoverySelection, assets.GetError());
				return;
			}
			RefreshProjectSceneList(candidate, assets);
		}

		AssetSources sources;
		sources.Select(assets.GetRootDirectory());
		sources.Register(candidate.GetScenesDirectory());
		auto config = candidate.GetGameConfig();
		const auto startup = candidate.GetStartupScene();
		const auto previousProjectRoot = !create && stage_ == DialogStage::OPEN_PROJECT &&
		                                         projectDialog_.ShouldRestorePreviousProjectSession()
		                                     ? missingRecentProject_ : std::filesystem::path{};
		const auto previousRoot = preferences_.projectScenes.contains(candidate.GetRoot())
		                              ? std::filesystem::path{} : previousProjectRoot;

		ProjectSceneRestore scene;
		if (!RestoreProjectScene(candidate, create, startup, previousRoot, scene)) {
			return;
		}

		document_.SetProjectRoot(candidate.GetRoot());
		project_ = std::move(candidate);
		exportCheckInterrupted_ = false;
		const bool copiedExportDraft = preferences_.CopyProjectExportDraft(
		    previousProjectRoot, project_.GetRoot());
		exportDialog_.SwitchProject(project_.GetRoot());
		if (const auto found = preferences_.gameExportDrafts.find(project_.GetRoot());
		    found != preferences_.gameExportDrafts.end()) {
			exportDialog_.RestoreDraft(found->second);
		}
		failedRestoredScene_.clear();
		playFailureReplay_.reset();
		exportConfig_ = std::move(config);
		assetSources_ = std::move(sources);
		assets_ = std::move(assets);
		assetsPanel_.Clear();
		assetsPanel_.RestoreDirectory(
		    preferences_.LastProjectAssetFolder(project_.GetRoot(), previousProjectRoot), assets_);
		stage_ = DialogStage::IDLE;

		const bool removedRecent = RemoveMissingRecentProject();
		const bool rememberedUnavailableScene =
		    RememberUnavailableProjectScene(scene, startup, previousRoot);
		const bool copiedSceneStates = CopyMovedProjectSceneStates(previousProjectRoot);
		SaveEditorSession(removedRecent || rememberedUnavailableScene || copiedSceneStates ||
		                  copiedExportDraft);
		FinishProjectSwitch(create, assetsReady, recoverySelection, startup, scene);
	} catch (const std::exception &error) {
		ReportProjectSwitchFailure(folder, reopenOnFailure, recoverySelection, error.what());
	}
}

void EditorScene::SaveEditorSession(bool force,
                                    const std::filesystem::path &sceneCopy) {
	if (!canSavePreferences_) {
		return;
	}

	auto current = preferences_;
	const auto recent = recentScenes_.GetPaths();
	current.recentScenes.assign(recent.begin(), recent.end());

	if (!project_.GetRoot().empty()) {
		current.lastProject = project_.GetRoot();
		if (auto draft = exportDialog_.GetDraft();
		    draft && current.gameExportDrafts.contains(project_.GetRoot())) {
			current.gameExportDrafts.insert_or_assign(project_.GetRoot(), std::move(*draft));
		}
		current.RememberProject(project_.GetRoot());
		// 自動で開いた代替シーンで、修復待ちの復帰先を上書きしない。
		if (failedRestoredScene_.empty()) {
			current.RememberProjectScene(project_.GetRoot(), document_.GetFilePath());
		}
		current.RememberProjectAssetFolder(project_.GetRoot(),
		                                  assetsPanel_.GetOpenDirectory());
	}

	const auto view = cameraController_.GetViewState();
	const auto selection = selection_.GetIds();
	current.RememberSceneView(document_.GetFilePath(), view);
	current.RememberSceneSelection(document_.GetFilePath(), selection);
	if (!sceneCopy.empty()) {
		current.RememberSceneView(sceneCopy, view);
		current.RememberSceneSelection(sceneCopy, selection);
	}

	if ((force || !(current == preferences_)) && current.Save()) {
		preferences_ = std::move(current);
	}
}

void EditorScene::ForgetUntitledPlayFailureReplay() {
	if (playFailureReplay_ && playFailureReplay_->path.empty()) {
		playFailureReplay_.reset();
	}
}

void EditorScene::OnUntitledSceneCreated() {
	ForgetUntitledPlayFailureReplay();
	exportDialog_.ForgetUntitledDraft();
	ClearRecovery();
	sceneCheckPanel_.Reset();
	clipboard_.DetachExternalReferences();
	frameRequest_ = FrameRequest::NONE;
	gizmo_.Cancel();
	gizmoEditActive_ = false;
	ResetSceneViewAndSelection();
	pendingPlayCamera_ = 0;
	inspectorPanel_.Clear();
}

bool EditorScene::OpenScene(const std::filesystem::path &path, bool reportError,
                            bool switchingProject,
                            const std::filesystem::path &previousLocation) {
	const auto previousPath = document_.GetFilePath();
	SaveEditorSession();
	const bool opened = document_.Open(path);

	if (!opened) {
		// 選び直しの画面では定期記録が止まるため、残った編集を記録する。
		RecordRecovery();
		if (reportError) {
			ShowError(std::format("Could not open {}. The current scene was kept.\n{}",
			                      PathUtils::ToUtf8(path), document_.GetError()));
		}
		return false;
	}

	if (!switchingProject && !failedRestoredScene_.empty() &&
	    project_.CanUseAsStartupScene(document_.GetFilePath())) {
		failedRestoredScene_.clear();
	}
	ForgetUntitledPlayFailureReplay();
	ClearRecovery();
	sceneCheckPanel_.OnSceneOpened(previousPath, document_.GetFilePath());
	clipboard_.DetachExternalReferences();
	frameRequest_ = FrameRequest::NONE;
	FinishEdit();
	if (!previousPath.empty() &&
	    PathUtils::IsSameFile(previousPath, document_.GetFilePath())) {
		// 同じシーンの再読み込みでは、設定の保存結果に関わらず現在の視点と選択を使う。
		selection_.RemoveMissing(document_.GetScene());
		hierarchyPanel_.OnSceneReloaded(document_.GetScene(), selection_.GetActiveId());
	} else {
		const auto &openedPath = document_.GetFilePath();
		// 場所を選び直したシーンに表示状態がなければ、移動前の記録を使う。
		const bool usePreviousLocation =
		    !previousLocation.empty() &&
		    (switchingProject || project_.CanUseAsStartupScene(openedPath)) &&
		    !preferences_.FindSceneView(openedPath) &&
		    preferences_.LastSceneSelection(openedPath).empty();
		RestoreSceneViewAndSelection(usePreviousLocation ? previousLocation : openedPath);
	}
	pendingPlayCamera_ = 0;
	inspectorPanel_.Clear();
	recentScenes_.Add(document_.GetFilePath());
	stage_ = DialogStage::IDLE;
	return true;
}

void EditorScene::ResetSceneViewAndSelection() {
	selection_.Clear();
	cameraController_.Reset();
	hierarchyPanel_.Clear();
}

void EditorScene::RestoreSceneViewAndSelection(const std::filesystem::path &source,
                                               const SceneRecovery::Snapshot *recovery) {
	ResetSceneViewAndSelection();

	const auto *view = recovery && recovery->view ? &*recovery->view
	                                              : preferences_.FindSceneView(source);
	if (view) {
		cameraController_.SetViewState(*view);
	}

	const auto lastSelection = recovery && recovery->selection
	                               ? std::span<const SceneObjectId>(*recovery->selection)
	                               : preferences_.LastSceneSelection(source);
	if (!lastSelection.empty()) {
		selection_.Set({lastSelection.begin(), lastSelection.end()});
		selection_.RemoveMissing(document_.GetScene());
		if (const auto active = selection_.GetActiveId()) {
			hierarchyPanel_.RequestReveal(active);
		}
	}
}

void EditorScene::ShowError(std::string message, SceneObjectId objectId,
                            std::filesystem::path scriptPath) {
	errorMessage_ = std::move(message);
	errorScriptPath_ = std::move(scriptPath);
	errorLoadingPlayScene_ = false;
	errorScenePath_.clear();
	failedSceneOpen_ = {};
	errorTestSave_.reset();
	errorPlayModelFile_.clear();
	errorPlayLogId_ = 0;
	errorActionMessage_.clear();
	failedAssetMoves_.clear();
	assetMoveFailurePath_.clear();
	assetMoveNameConflict_ = false;
	failedAssetMoveWasCutPaste_ = false;
	sceneSaveFailure_ = SceneSaveFailure::NONE;
	errorObjectId_ = document_.GetScene().Contains(objectId) ? objectId : 0;
	errorOpenRequested_ = true;

	pendingAction_ = EditorAction::NONE;
	stage_ = DialogStage::ERROR;
}

void EditorScene::ShowSceneSaveError() {
	const auto action = pendingAction_;
	if (action == EditorAction::WRITE_GAME_EXPORT) {
		exportDialog_.PreserveDraft();
	}
	ShowError(document_.GetError());
	sceneSaveFailure_ = document_.HasSaveConflict() ? SceneSaveFailure::CONFLICT
	                                               : SceneSaveFailure::OTHER;
	pendingAction_ = action;
}

bool EditorScene::IsBusy() const {
	return stage_ != DialogStage::IDLE || exitQueued_ || closeApproved_;
}

bool EditorScene::ApplyInspectorMeshRequest(
    const InspectorPanel::ObjectRequest &request, const SceneObject &object) {
	auto &history = document_.GetHistory();
	bool applied = false;

	switch (request.action) {
	case InspectorPanel::ObjectAction::ADD_MESH:
		applied = object.mesh ||
		          history.SetMesh(request.objectId, MeshComponent{});
		break;
	case InspectorPanel::ObjectAction::REMOVE_MESH:
		applied = history.SetMesh(request.objectId, std::nullopt);
		break;
	case InspectorPanel::ObjectAction::ADD_MESH_RENDERER:
		applied = object.meshRenderer ||
		          history.SetMeshRenderer(request.objectId,
		                                  MeshRendererComponent{});
		break;
	case InspectorPanel::ObjectAction::REMOVE_MESH_RENDERER:
		applied =
		    history.SetMeshRenderer(request.objectId, std::nullopt);
		break;
	default:
		return false;
	}

	if (!applied) {
		ShowError(
		    "Could not change the Mesh or Mesh Renderer component.");
	}
	return true;
}

void EditorScene::ApplyInspectorTransformOrCameraRequest(
    const InspectorPanel::ObjectRequest &request, const SceneObject &object) {
	bool applied = false;

	if (request.action == InspectorPanel::ObjectAction::PASTE_TRANSFORM) {
		if (const auto *copied = clipboard_.GetTransform()) {
			applied = document_.GetHistory().SetTransform(request.objectId, *copied);
		}
	} else if (request.action ==
	           InspectorPanel::ObjectAction::RESET_TRANSFORM) {
		applied = document_.GetHistory().ResetTransform(request.objectId);
	} else if (request.action ==
	               InspectorPanel::ObjectAction::ALIGN_CAMERA_VIEW) {
		applied = document_.GetHistory().AlignCameraView(
		    request.objectId, cameraController_.GetPose());
	} else if (request.action == InspectorPanel::ObjectAction::ADD_CAMERA &&
	           !object.camera) {
		applied = document_.GetHistory().SetCamera(request.objectId,
		                                           CameraComponent{});
	} else if (request.action ==
	               InspectorPanel::ObjectAction::MAKE_PRIMARY_CAMERA &&
	           object.camera) {
		auto camera = *object.camera;
		camera.primary = true;
		applied =
		    document_.GetHistory().SetCamera(request.objectId, camera);
	}

	if (!applied) {
		if (request.action ==
		        InspectorPanel::ObjectAction::ALIGN_CAMERA_VIEW) {
			ShowError("Could not align the Camera. Check its Transform and "
			          "Follow Camera target and settings.");
		} else if (request.action ==
		               InspectorPanel::ObjectAction::ADD_CAMERA ||
		           request.action ==
		               InspectorPanel::ObjectAction::MAKE_PRIMARY_CAMERA) {
			ShowError("Could not update the Camera. Check its component "
			          "settings.");
		} else {
			ShowError("Could not change the object's Transform.");
		}
	}
}

void EditorScene::ApplyInspectorRequest(
    const InspectorPanel::ObjectRequest &request) {
	if (request.action == InspectorPanel::ObjectAction::NONE) {
		return;
	}

	try {
		FinishEdit();
		const auto *object = document_.GetScene().FindObject(request.objectId);

		if (!object) {
			ShowError("Could not find the object to edit.");
			return;
		}

		if (request.action == InspectorPanel::ObjectAction::PLAY_FROM_CAMERA) {
			if (!playMode_.IsPlaying() && object->camera) {
				pendingPlayCamera_ = request.objectId;
			}

			return;
		}

		if (ApplyInspectorMeshRequest(request, *object))
			return;

		if (request.action == InspectorPanel::ObjectAction::COPY_TRANSFORM) {
			if (!clipboard_.CopyTransform(object->transform)) {
				ShowError("Could not copy an invalid Transform.");
			}

			return;
		}

		ApplyInspectorTransformOrCameraRequest(request, *object);
	} catch (const std::exception &error) {
		Logger::Error(std::format("EditorScene::ApplyInspectorRequest: {}",
		                          error.what()));
		ShowError(
		    "Could not apply the Inspector action. See the log for details.");
	}
}

void EditorScene::RestoreHistory(std::size_t index) {
	try {
		FinishEdit();

		if (!document_.GetHistory().MoveTo(index)) {
			ShowError("Could not restore the selected history state. The scene "
			          "was not changed.");
		}
	} catch (const std::exception &error) {
		Logger::Error(
		    std::format("EditorScene::RestoreHistory: {}", error.what()));
		ShowError("Could not restore history. See the log for details.");
	}
}

bool EditorScene::ChangeVisibility(std::span<const SceneObjectId> objectIds,
                                   bool visible) {
	try {
		FinishEdit();

		// 全対象を確認してから、一括変更を履歴へ反映する
		for (const auto id : objectIds) {
			const auto *object = document_.GetScene().FindObject(id);

			if (!object) {
				ShowError("Could not find an object to change its visibility.");
				return false;
			}
		}

		if (!document_.GetHistory().SetVisibility(objectIds, visible)) {
			ShowError("Could not change model visibility.");
			return false;
		}

		return true;
	} catch (const std::exception &error) {
		Logger::Error(
		    std::format("EditorScene::ChangeVisibility: {}", error.what()));
		ShowError(
		    "Could not change model visibility. See the log for details.");
		return false;
	}
}

bool EditorScene::AssignModel(SceneObjectId objectId,
                              const std::filesystem::path &modelPath) {
	try {
		FinishEdit();

		if (modelPath.empty() || !models_.Load(modelPath)) {
			ShowError("Could not load the model. The current model was kept.");
			return false;
		}

		const auto *object = document_.GetScene().FindObject(objectId);
		const bool preload = object && object->mesh && object->mesh->preload;
		if (!document_.GetHistory().SetMesh(objectId, MeshComponent{modelPath, preload})) {
			ShowError("Could not change the object's model.");
			return false;
		}

		return true;
	} catch (const std::exception &error) {
		Logger::Error(
		    std::format("EditorScene::AssignModel: {}", error.what()));
		ShowError(
		    "Could not change the object's model. See the log for details.");
		return false;
	}
}

void EditorScene::ReloadAsset(const std::filesystem::path &path) {
	std::string error;
	bool reloaded = false;
	try {
		FinishEdit();
		if (PathUtils::IsImageFile(path)) {
			reloaded = materials_.ReloadTexture(path) &&
			           renderer_.ReloadCanvasImage(path, error) &&
			           playMode_.ReloadCanvasImage(path, error);
		} else {
			reloaded = static_cast<bool>(models_.Reload(path));
		}
	} catch (const std::exception &failure) {
		error = failure.what();
		Logger::Error(error, path);
	}

	sceneCheckPanel_.RequestRecheckIfOpen();
	if (!reloaded) {
		ShowError(std::format("Could not reload {}.\n{}", PathUtils::ToUtf8(path),
		                      error.empty() ? "See the log for details." : error));
	}
}

bool EditorScene::PlaceModel(const std::filesystem::path &modelPath,
                             const Ray *ray) {
	try {
		if (modelPath.empty()) {
			return false;
		}

		ModelPlacement::Surface surface;
		if (ray && !ModelPlacement::GetSurface(*ray, document_.GetScene(), surface,
		                                       sceneGrid_.GetSettings().height)) {
			ShowError("Could not determine the model placement surface.");
			return false;
		}

		const auto model = models_.Load(modelPath);
		if (!model) {
			ShowError("Could not load the model. See the log for details.");
			return false;
		}

		DirectX::XMFLOAT3 position{};
		if (ray) {
			std::array<DirectX::XMFLOAT3, 8> bounds;
			if (!models_.GetLocalBounds(model, bounds) ||
			    !ModelPlacement::GetSurfaceTranslation(surface, bounds, position)) {
				ShowError("Could not determine the model bounds or placement position.");
				return false;
			}
			if (gizmo_.IsSnapping() && !ModelPlacement::SnapAlongSurface(
			        surface, gizmo_.GetSnapSettings().translation, position)) {
				ShowError("Could not snap the model placement position.");
				return false;
			}
		}

		FinishEdit();
		SceneObject object;
		object.name = PathUtils::ToUtf8(modelPath.stem());
		object.mesh = MeshComponent{modelPath};
		object.meshRenderer = MeshRendererComponent{};
		object.transform.translation = position;
		// 配置位置も追加時のスナップショットへ含め、1回のUndo・Redoで復元する
		auto ids = document_.GetHistory().CreateObjects({std::move(object)});

		if (ids.empty()) {
			ShowError("Could not create the model object.");
			return false;
		}

		selection_.Set(std::move(ids));
		return true;
	} catch (const std::exception &error) {
		Logger::Error(std::format("EditorScene::PlaceModel: {}", error.what()));

		ShowError("Could not place the model. See the log for details.");
		return false;
	}
}

void EditorScene::FinishEdit() {
	document_.GetHistory().CommitEdit();

	gizmo_.Cancel();
	gizmoEditActive_ = false;
	sceneViewPanel_.CancelSelection();
}

namespace {

void CollectSceneSelection(const Scene &scene, const SceneRenderer &renderer,
                           std::span<const SceneObjectId> excluded,
                           bool showObjectMarkers, const SelectionFrustum &volume,
                           std::vector<SceneObjectId> &ids) {
	for (const auto &[id, object] : scene.GetObjects()) {
		if (!SceneActivity::IsActive(scene, id) ||
		    std::find(excluded.begin(), excluded.end(), id) != excluded.end()) {
			continue;
		}

		std::array<DirectX::XMFLOAT3, 8> corners;
		const bool missingModel = renderer.IsModelUnavailable(id);
		const bool boundsReady =
		    (!object.HasMesh() || !object.meshRenderer || missingModel)
		        ? showObjectMarkers &&
		              ObjectMarkers::GetBounds(scene, id, corners, missingModel)
		        : !object.IsHidden() && renderer.GetObjectBounds(id, corners);

		if (boundsReady && volume.Intersects(corners) &&
		    std::find(ids.begin(), ids.end(), id) == ids.end()) {
			ids.push_back(id);
		}
	}
}

} // namespace

bool EditorScene::ApplySceneSelection(
    const SceneViewPanel::SelectionRequest &request,
    const DirectX::XMFLOAT4X4 &view, const DirectX::XMFLOAT4X4 &projection,
    bool runtimeScene) {
	using Action = SceneViewPanel::SelectionRequest::Action;
	if (request.action == Action::NONE) {
		return false;
	}

	const auto &scene =
	    runtimeScene ? playMode_.GetSession().GetScene() : document_.GetScene();
	auto &renderer = runtimeScene ? playSceneRenderer_ : renderer_;
	auto &selection = runtimeScene ? playSelection_ : selection_;
	const auto excluded = runtimeScene
	                          ? std::span<const SceneObjectId>{}
	                          : hierarchyPanel_.GetScenePickingDisabledIds();

	if (request.action == Action::CLICK) {
		float modelDistance = (std::numeric_limits<float>::max)();
		SceneObjectId picked = renderer.Pick(
		    request.minimum.x, request.minimum.y, modelDistance, excluded);
		Ray ray;

		if (showObjectMarkers_ &&
		    renderer.CreatePickingRay(request.minimum.x, request.minimum.y,
		                              ray)) {
			if (const auto marker = ObjectMarkers::Pick(
			        scene, ray, modelDistance, &renderer, excluded)) {
				picked = marker;
			}
		}

		return request.additive ? selection.Toggle(picked)
		                        : selection.SelectOnly(picked);
	}

	if (request.action != Action::BOX) {
		return false;
	}

	SelectionFrustum volume;

	if (!volume.Initialize(view, projection, request.minimum,
	                       request.maximum)) {
		return false;
	}

	std::vector<SceneObjectId> ids;

	if (request.additive) {
		const auto current = selection.GetIds();
		ids.assign(current.begin(), current.end());
	}

	CollectSceneSelection(scene, renderer, excluded, showObjectMarkers_, volume, ids);

	const auto current = selection.GetIds();

	if (std::equal(current.begin(), current.end(), ids.begin(), ids.end())) {
		return false;
	}

	return selection.Set(std::move(ids));
}

bool EditorScene::MakeSelectionTransform(Transform &transform) const {
	return SelectionPivot::Make(document_.GetScene(), selection_,
	                            gizmo_.GetPivotMode(), transform);
}

namespace {
bool CanFrameFromViewport(const ViewportInput &viewport, bool hierarchyFocused) {
	return viewport.applicationFocused && (viewport.windowFocused || hierarchyFocused) &&
	       !viewport.widgetActive && !viewport.rightDown && !viewport.middleDown;
}
} // namespace

EditorScene::FrameRequest
EditorScene::ReadFrameShortcut(const ViewportInput &viewport,
                               bool hierarchyFocused) const {
	if (IsBusy() || !CanFrameFromViewport(viewport, hierarchyFocused) ||
	    ui_.IsTextInputActive() || ImGui::IsAnyItemActive() ||
	    gizmo_.IsUsing() || sceneViewPanel_.IsSelecting() ||
	    document_.GetHistory().IsEditing()) {
		return FrameRequest::NONE;
	}

	const Keyboard &keyboard = input_.GetKeyboard();

	if (keyboard.IsDown(Key::CTRL) || keyboard.IsDown(Key::ALT) ||
	    !keyboard.IsPressed(Key::F)) {
		return FrameRequest::NONE;
	}

	return keyboard.IsDown(Key::SHIFT) ? FrameRequest::ALL
	                                   : FrameRequest::SELECTED;
}

void EditorScene::ShowSceneView() {
	windowFocusRequest_ = "Scene";
	sceneViewPanel_.Show();
}

namespace {

bool GetFrameObjectBounds(const Scene &scene, const SceneRenderer &renderer,
                          const EditorSelection &selection, bool selectedOnly,
                          SceneObjectId id, const SceneObject &object,
                          std::array<DirectX::XMFLOAT3, 8> &corners) {
	if ((!selectedOnly && !SceneActivity::IsActive(scene, id)) ||
	    (object.IsHidden() && object.HasMesh()) ||
	    (selectedOnly && !selection.Contains(id))) {
		return false;
	}

	const bool missingModel = renderer.IsModelUnavailable(id);
	bool boundsReady =
	    (!object.HasMesh() || !object.meshRenderer || missingModel)
	        ? ObjectFrameBounds::Get(scene, id, corners, missingModel)
	        : renderer.GetObjectBounds(id, corners);
	// 非アクティブな選択物体はColliderか原点へ寄せられる。
	if (!boundsReady &&
	    !SceneActivity::IsActive(scene, id)) {
		boundsReady = ObjectFrameBounds::Get(scene, id, corners, true);
	}
	return boundsReady;
}

} // namespace

bool EditorScene::FrameObjects(FrameRequest request,
                               const DirectX::XMFLOAT4X4 &projection,
                               bool runtimeScene) {
	const auto &scene =
	    runtimeScene ? playMode_.GetSession().GetScene() : document_.GetScene();

	auto &renderer = runtimeScene ? playSceneRenderer_ : renderer_;
	const auto &selection = runtimeScene ? playSelection_ : selection_;
	DirectX::XMFLOAT3 minimum{};
	DirectX::XMFLOAT3 maximum{};
	bool found = false;
	const bool selectedOnly = request == FrameRequest::SELECTED;

	for (const auto &[id, object] : scene.GetObjects()) {
		std::array<DirectX::XMFLOAT3, 8> corners;
		if (!GetFrameObjectBounds(scene, renderer, selection, selectedOnly,
		                          id, object, corners)) {
			continue;
		}

		for (const auto &corner : corners) {
			if (!found) {
				minimum = maximum = corner;
				found = true;
			} else {
				minimum.x = (std::min)(minimum.x, corner.x);
				minimum.y = (std::min)(minimum.y, corner.y);
				minimum.z = (std::min)(minimum.z, corner.z);
				maximum.x = (std::max)(maximum.x, corner.x);
				maximum.y = (std::max)(maximum.y, corner.y);
				maximum.z = (std::max)(maximum.z, corner.z);
			}
		}
	}

	if (!found) {
		return false;
	}

	std::array<DirectX::XMFLOAT3, 8> corners;

	for (std::size_t i = 0; i < corners.size(); ++i) {
		corners[i] = {
		    (i & 1) ? maximum.x : minimum.x,
		    (i & 2) ? maximum.y : minimum.y,
		    (i & 4) ? maximum.z : minimum.z,
		};
	}

	if (!cameraController_.FrameBounds(corners, projection)) {
		Logger::Warning(
		    "EditorScene: 対象物体を現在の描画範囲に収められませんでした。");
		return false;
	}

	return true;
}

void EditorScene::UpdatePlaySceneCamera(const Scene &runtime, float deltaTime,
                                       EditorAction action, bool hierarchyFocused) {
	ViewportInput viewport = sceneViewPanel_.GetInput();

	if (IsBusy() || ui_.IsTextInputActive() || ImGui::IsAnyItemActive() ||
	    sceneViewPanel_.IsSelecting()) {
		viewport = {};
	}

	ViewportInput frameInput = viewport;

	if (hierarchyFocused) {
		frameInput.applicationFocused = !ImGui::GetIO().AppFocusLost;
	}

	const auto requestedFrame =
	    action == EditorAction::FRAME_SELECTED ? FrameRequest::SELECTED
	    : action == EditorAction::FRAME_ALL
	        ? FrameRequest::ALL
	        : ReadFrameShortcut(frameInput, hierarchyFocused);

	if (requestedFrame != FrameRequest::NONE) {
		playFrameRequest_ = requestedFrame;
	}

	DirectX::XMFLOAT3 activePosition;
	const bool hasActive = SceneHierarchy::GetWorldPosition(
	    runtime, playSelection_.GetActiveId(), activePosition);
	cameraController_.Update(input_, viewport, deltaTime,
	                         hasActive ? &activePosition : nullptr);
}

bool EditorScene::UpdatePlaySceneOverlays(const Scene &runtime) {
	if ((showGrid_ && !sceneGrid_.Update(playSceneRenderer_, cameraController_.GetPose().position,
	                                      sceneProjection_.farClip)) ||
	    (showSelectedColliders_ &&
	     !colliderBounds_.Update(playSceneRenderer_, runtime, playSelection_.GetIds())) ||
	    (showObjectMarkers_ &&
	     !objectMarkers_.Update(playSceneRenderer_, runtime,
	                            playSelection_.GetIds()))) {
		return false;
	}

	if (!std::ranges::all_of(playSelection_.GetIds(), [&](SceneObjectId id) {
	        return selectionBounds_.Update(playSceneRenderer_, id);
	    }))
		return false;

	playSceneReady_ = playSceneRenderer_.UpdateDebugLines();
	return playSceneReady_;
}

bool EditorScene::UpdatePlaySceneView(float deltaTime, EditorAction action,
                                      bool hierarchyFocused) {
	const auto &runtime = playMode_.GetSession().GetScene();
	UpdatePlaySceneCamera(runtime, deltaTime, action, hierarchyFocused);
	auto *target = sceneViewPanel_.GetRenderTexture();

	if (!target) {
		return true;
	}

	std::string renderError;
	if (!playMode_.GetSession().UpdateRenderingEffects(playSceneRenderer_, renderError)) {
		Logger::Error(renderError);
		return false;
	}

	const auto updateSceneView = [&] {
		return playSceneRenderer_.SetCameraSettings(sceneProjection_) &&
		       playSceneRenderer_.SetFallbackAmbient(playMode_.GetFallbackAmbient()) &&
		       playSceneRenderer_.SetCameraPose(cameraController_.GetPose()) &&
		       playSceneRenderer_.Update(target->GetWidth(), target->GetHeight());
	};
	if (!updateSceneView()) {
		return false;
	}

	DirectX::XMFLOAT4X4 view, projection;

	if (!playSceneRenderer_.GetCameraMatrices(view, projection)) {
		return false;
	}

	const auto selectionRequest =
	    sceneViewPanel_.UpdateSelection(ui_, !IsBusy(), false);

	try {
		if (ApplySceneSelection(selectionRequest, view, projection, true)) {
			playHierarchyPanel_.RequestReveal(playSelection_.GetActiveId());
		}
	} catch (const std::exception &error) {
		Logger::Error(
		    std::format("EditorScene::SelectRuntimeObject: {}", error.what()));
		ShowError("Could not select runtime objects. See the log for details.");
	}

	const auto frameRequest = playFrameRequest_;
	playFrameRequest_ = FrameRequest::NONE;

	if (frameRequest != FrameRequest::NONE &&
	    FrameObjects(frameRequest, projection, true) && !updateSceneView()) {
		return false;
	}

	return UpdatePlaySceneOverlays(runtime);
}

void EditorScene::SynchronizePlayScene() {
	if (!playMode_.IsPlaying()) {
		playSceneRevision_ = 0;
		return;
	}

	const auto revision = playMode_.GetSession().GetSceneRevision();

	if (playSceneRevision_ != 0 && playSceneRevision_ != revision) {
		ClearPlaySelection();
		playSelectionActive_ = true;
	}

	playSceneRevision_ = revision;
}

void EditorScene::ClearPlaySelection() {
	sceneViewPanel_.CancelSelection();
	playSelection_.Clear();
	playHierarchyPanel_.Clear();
	playSelectionActive_ = false;
	playFrameRequest_ = FrameRequest::NONE;
}

void EditorScene::DuplicateSelectedObjects() {
	if (!HasSelection()) {
		return;
	}

	try {
		auto createdIds =
		    document_.GetHistory().DuplicateObjects(selection_.GetIds());

		if (createdIds.empty()) {
			ShowError("Could not duplicate the selected objects.");
			return;
		}

		if (!selection_.Set(std::move(createdIds))) {
			ShowError("Could not select the duplicated objects.");
		}
	} catch (const std::exception &error) {
		Logger::Error(std::format(
		    "EditorScene: 物体の一括複製に失敗しました: {}", error.what()));

		ShowError("Could not duplicate the selected objects. "
		          "See the log for details.");
	}
}

void EditorScene::DeleteSelectedObjects() {
	if (!HasSelection()) {
		return;
	}

	try {
		if (!document_.GetHistory().DeleteObjects(selection_.GetIds())) {
			ShowError("Could not delete the selected objects.");
			return;
		}

		selection_.Clear();
	} catch (const std::exception &error) {
		Logger::Error(std::format(
		    "EditorScene: 物体の一括削除に失敗しました: {}", error.what()));

		ShowError("Could not delete the selected objects. "
		          "See the log for details.");
	}
}

void EditorScene::CopySelectedObjects(bool cut) {
	if (!HasSelection()) {
		return;
	}

	try {
		if (!clipboard_.Copy(document_.GetScene(), selection_.GetIds())) {
			ShowError("Could not copy the selected objects.");
			return;
		}

		if (cut) {
			DeleteSelectedObjects();
		}
	} catch (const std::exception &error) {
		Logger::Error(std::format("EditorScene: 物体のコピーに失敗しました: {}",
		                          error.what()));
		ShowError("Could not copy objects. See the log for details.");
	}
}

void EditorScene::PasteObjects() {
	if (!clipboard_.HasObjects()) {
		return;
	}

	try {
		if (auto unavailable = clipboard_.FindUnavailableAsset(); !unavailable.empty()) {
			auto message = "Could not paste objects because a referenced file is unavailable: " +
			               PathUtils::ToUtf8(unavailable);
			Logger::Error(message, unavailable);
			ShowError(std::move(message));
			consolePanel_.Show();
			return;
		}
		const auto copied = clipboard_.GetObjects();
		std::vector<SceneObject> objects(copied.begin(), copied.end());

		for (auto &object : objects) {
			object.name += " Copy";
		}

		auto ids = document_.GetHistory().CreateObjects(
		    std::move(objects), clipboard_.GetSourceIds());

		if (ids.empty()) {
			ShowError("Could not paste the copied objects.");
			return;
		}

		selection_.Set(std::move(ids));
	} catch (const std::exception &error) {
		Logger::Error(std::format(
		    "EditorScene: 物体の貼り付けに失敗しました: {}", error.what()));
		ShowError("Could not paste objects. See the log for details.");
	}
}

bool EditorScene::HasSelection() const {
	if (selection_.GetCount() == 0) {
		return false;
	}

	const Scene &scene = document_.GetScene();

	return std::ranges::all_of(selection_.GetIds(), [&](SceneObjectId id) {
		return scene.Contains(id);
	});
}

bool EditorScene::HasSingleSelection() const {
	return selection_.GetCount() == 1 &&
	       document_.GetScene().Contains(selection_.GetActiveId());
}
