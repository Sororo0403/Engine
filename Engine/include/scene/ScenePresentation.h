#pragma once

#include "scene/SceneAudioPlayer.h"
#include "scene/SceneRenderer.h"

namespace ScenePresentation {
/// シーン開始・遷移時は、モデルの事前読み込みに成功してから音声を開始する。
inline bool Prepare(SceneRenderer &renderer, SceneAudioPlayer &audio,
                    const CameraPose &camera, bool paused,
                    const SceneAudioActions &actions, std::string &error,
                    SceneObjectId *invalidObject) {
	return renderer.PrepareSceneModels(error, invalidObject) &&
	       audio.Start(camera, paused, error, invalidObject, actions);
}
}
