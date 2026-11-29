#include "gameplay/EditorPlaySession.h"
#include "gameplay/SceneCameraUtils.h"
#include "gameplay/SceneScripts.h"
#include "gameplay/SceneValidation.h"
#include "scene/ScenePresentation.h"

#include <cmath>
#include <exception>
#include <utility>

namespace {
bool ApplyCameraOverride(Scene &snapshot, SceneObjectId cameraOverride,
                         std::string &error, SceneObjectId *invalidObject) {
	const auto fail = [&](std::string_view message, SceneObjectId object) {
		error = message;
		if (invalidObject) {
			*invalidObject = object;
		}
		return false;
	};
	if (!SceneCameraUtils::IsActiveCamera(snapshot, cameraOverride)) {
		return fail("Choose an existing active Camera for Play.", cameraOverride);
	}

	// Primaryの重複など、元のシーンの問題を上書き指定で隠さない。
	// 指定Cameraを使うため、未使用の予備姿勢は標準値で検証する。
	const auto issues = SceneValidation::Inspect(snapshot, CameraPose{});
	if (!issues.empty()) {
		return fail(issues.front().message, issues.front().objectId);
	}

	return SceneCameraUtils::SetPrimary(snapshot, cameraOverride);
}
}

void EditorPlaySession::ConfigureResources(ModelManager &models, SceneRenderer &renderer,
                                           AudioClipManager &clips) {
	ScenePresentation::ConfigureSimulationResources(simulation_, models, renderer, clips);
}

bool EditorPlaySession::Start(const Scene &scene, std::string &error,
                              const CameraPose &fallbackPose,
                              SceneObjectId *invalidObject,
                              SceneObjectId cameraOverride,
                              std::string initialScriptData) {
	if (invalidObject) {
		*invalidObject = 0;
	}

	try {
		const Scene *source = &scene;
		Scene cameraOverrideScene;
		if (cameraOverride != 0) {
			cameraOverrideScene.CopyFrom(scene);
			if (!ApplyCameraOverride(cameraOverrideScene, cameraOverride, error, invalidObject))
				return false;
			source = &cameraOverrideScene;
		}

		if (!simulation_.Start(*source, error, fallbackPose, invalidObject,
		                       initialScriptData)) {
			return false;
		}

		startSnapshot_.emplace(StartSnapshot{
		    .scene = simulation_.GetRestartSource(),
		    .fallbackPose = fallbackPose,
		    .scriptData = std::move(initialScriptData),
		});
		StartPlaybackClock(false);
		return true;
	} catch (const std::exception &exception) {
		error = exception.what();
		return false;
	}
}

bool EditorPlaySession::Restart(std::string &error,
                                std::filesystem::path *failedScript,
                                SceneObjectId *sourceObject) {
	if (failedScript) {
		failedScript->clear();
	}
	if (sourceObject) {
		*sourceObject = 0;
	}
	if (!IsPlaying() || !startSnapshot_) {
		error = "Start Play before restarting.";
		return false;
	}

	SceneObjectId invalidObject = 0;
	const auto &snapshot = *startSnapshot_;
	const bool wasPaused = clock_.IsPaused();
	if (!simulation_.Start(*snapshot.scene, error, snapshot.fallbackPose,
	                       &invalidObject, snapshot.scriptData)) {
		if (failedScript) {
			*failedScript = SceneScripts::FindFailedScript(*snapshot.scene, invalidObject, error);
		}
		if (sourceObject && snapshot.scene->Contains(invalidObject)) {
			*sourceObject = invalidObject;
		}
		return false;
	}

	StartPlaybackClock(wasPaused);
	return true;
}

void EditorPlaySession::StartPlaybackClock(bool paused) {
	clock_.Start(paused);

	if (paused) {
		simulation_.CancelUIInput();
	}
}

void EditorPlaySession::Stop() {
	simulation_.Stop();
	startSnapshot_.reset();
	clock_.Stop();
}

void EditorPlaySession::TogglePause() {
	clock_.TogglePause();
}

void EditorPlaySession::RequestStep() {
	clock_.RequestStep();
}

bool EditorPlaySession::Update(float seconds, const SceneControls &controls,
                               const UIInput &uiInput,
                               std::span<const GameActionState> actions,
                               SceneObjectId *invalidObject,
                               std::span<const GameActionBinding> destinationBindings,
                               float frameTimeLimit) {
	if (invalidObject) {
		*invalidObject = 0;
	}

	if (!IsPlaying() || !std::isfinite(seconds) || seconds < 0) {
		return false;
	}

	const auto frame = clock_.Advance(seconds);
	switch (frame.action) {
	case PlaybackClock::FrameAction::SKIP_INITIAL:
		return true;
	case PlaybackClock::FrameAction::IDLE:
		simulation_.CancelUIInput();
		return true;
	case PlaybackClock::FrameAction::ADVANCE:
		return simulation_.UpdateWithControls(frame.seconds, controls, uiInput, actions,
		                                      invalidObject, destinationBindings, frameTimeLimit);
	}
	return false;
}

bool EditorPlaySession::IsPlaying() const {
	return simulation_.IsPlaying();
}

bool EditorPlaySession::UpdateRenderingEffects(SceneRenderer &renderer,
                                               std::string &error) const {
	return renderer.UpdateSimulationEffects(simulation_, error);
}

bool EditorPlaySession::UpdateGameView(SceneRenderer &renderer, int width, int height,
                                      float fallbackAmbient, std::string &error) const {
	return renderer.UpdateGameView(simulation_, error, width, height, fallbackAmbient);
}

bool EditorPlaySession::IsPaused() const {
	return IsPlaying() && clock_.IsPaused();
}

SceneObjectId EditorPlaySession::GetInputCharacterObjectId() const {
	return simulation_.GetInputCharacterObjectId();
}

const Scene &EditorPlaySession::GetScene() const {
	return simulation_.GetScene();
}

SceneObjectId EditorPlaySession::GetCameraObjectId() const {
	return simulation_.GetCameraObjectId();
}

const CameraPose &EditorPlaySession::GetCameraPose() const {
	return simulation_.GetCameraPose();
}

const CameraSettings &EditorPlaySession::GetCameraSettings() const {
	return simulation_.GetCameraSettings();
}
