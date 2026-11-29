#include "gameplay/EditorPlaySession.h"
#include "gameplay/SceneCameraUtils.h"
#include "gameplay/SceneScripts.h"
#include "gameplay/SceneValidation.h"
#include "scene/SceneActivity.h"
#include "scene/SceneRenderer.h"

#include <cmath>
#include <exception>
#include <utility>

namespace {
bool ApplyCameraOverride(Scene &snapshot, SceneObjectId cameraOverride,
                         std::string &error, SceneObjectId *invalidObject) {
	const auto *selected = snapshot.FindObject(cameraOverride);

	if (!selected ||
	    !SceneActivity::IsActive(snapshot, cameraOverride) ||
	    !selected->camera) {
		error = "Choose an existing active Camera for Play.";

		if (invalidObject) {
			*invalidObject = cameraOverride;
		}

		return false;
	}

	// Primaryの重複など、元のシーンの問題を上書き指定で隠さない。
	// 指定Cameraを使うため、未使用の予備姿勢は標準値で検証する。
	const auto issues =
	    SceneValidation::Inspect(snapshot, CameraPose{});

	if (!issues.empty()) {
		error = issues.front().message;

		if (invalidObject) {
			*invalidObject = issues.front().objectId;
		}

		return false;
	}

	SceneCameraUtils::SetPrimary(snapshot, cameraOverride);
	return true;
}
}

void EditorPlaySession::ConfigureResources(SceneRenderer &renderer, AudioClipManager &clips) {
	renderer.ConfigureSimulationResources(simulation_, clips);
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
		    simulation_.GetRestartSource(), fallbackPose, std::move(initialScriptData)});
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

	StartPlaybackClock(clock_.IsPaused());
	return true;
}

void EditorPlaySession::StartPlaybackClock(bool paused) {
	clock_.Start(paused);

	if (paused) {
		simulation_.CancelUIInput();
	}

	firstFrame_ = true;
}

void EditorPlaySession::Stop() {
	simulation_.Stop();
	startSnapshot_.reset();
	clock_.Stop();
	firstFrame_ = false;
}

void EditorPlaySession::TogglePause() {
	clock_.TogglePause();
}

void EditorPlaySession::RequestStep() {
	clock_.RequestStep();
}

bool EditorPlaySession::Update(float seconds, const CharacterInput &input,
                               const OrbitCameraInput &cameraInput,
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

	if (firstFrame_) {
		firstFrame_ = false;
		// 通常再生では初期化にかかった時間を除外する。一時停止中のStepは固定時間で進める。
		if (!clock_.IsPaused()) {
			return true;
		}
	}

	const auto time = clock_.Advance(seconds);

	if (!time) {
		simulation_.CancelUIInput();
		return true;
	}

	return simulation_.Update(*time, input, cameraInput, uiInput, actions,
	                          invalidObject, destinationBindings, frameTimeLimit);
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
