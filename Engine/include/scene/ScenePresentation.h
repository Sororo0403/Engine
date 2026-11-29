#pragma once

#include "scene/SceneAudioPlayer.h"
#include "scene/SceneRenderer.h"

namespace ScenePresentation {
/// シーン開始・遷移時は、モデルの事前読み込みに成功してから音声を開始する。
inline bool PrepareScene(SceneRenderer &renderer, SceneAudioPlayer &audio,
                         const CameraPose &camera, bool paused,
                         const SceneAudioActions &actions, std::string &error,
                         SceneObjectId *invalidObject) {
	return renderer.PrepareSceneModels(error, invalidObject) &&
	       audio.Start(camera, paused, error, invalidObject, actions);
}

/// 通常は再生状態を同期し、シーンが変わったフレームは素材準備からやり直す。
inline bool UpdateAudio(SceneRenderer &renderer, SceneAudioPlayer &audio,
                        const CameraPose &camera, bool sceneChanged, bool paused,
                        const SceneAudioActions &actions, std::string &error,
                        SceneObjectId *invalidObject) {
	if (sceneChanged)
		return PrepareScene(renderer, audio, camera, paused, actions, error, invalidObject);
	return audio.Update(camera, paused, error, invalidObject, actions);
}
}
