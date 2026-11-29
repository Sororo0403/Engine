#pragma once

#include "gameplay/SceneSimulation.h"
#include "graphics/model/ModelManager.h"
#include "scene/SceneAudioPlayer.h"
#include "scene/SceneRenderer.h"

namespace ScenePresentation {
/// 試遊と配布版で同じ素材管理を使う。登録先の参照は実行中も有効であること。
inline void ConfigureSimulationResources(SceneSimulation &simulation,
                                         ModelManager &models,
                                         SceneRenderer &renderer,
                                         AudioClipManager &clips) {
	simulation.SetResourceLoaders({
	    .loadAnimatorModel = [&models](const std::filesystem::path &path, std::string &error) {
		    return models.LoadAnimationData(path, error);
	    },
	    .preparePrefabs = [&renderer, &clips](auto prefabs, std::string &error) {
		    return renderer.PreparePrefabResources(prefabs, clips, error);
	    },
	});
}

/// シーン開始・遷移時は、モデルの事前読み込みに成功してから音声を開始する。
inline bool PrepareScene(SceneRenderer &renderer, SceneAudioPlayer &audio,
                         const CameraPose &camera, bool paused,
                         const SceneAudioActions &actions, std::string &error,
                         SceneObjectId *invalidObject) {
	return renderer.PrepareSceneModels(error, invalidObject) &&
	       audio.Start(camera, paused, error, invalidObject, actions);
}

enum class AudioUpdate { SYNC, PREPARE_SCENE };

/// フレーム中にシーンが切り替わった場合は、新しいシーンの音声を開始する。
inline AudioUpdate AudioUpdateForFrame(bool sceneChanged) {
	return sceneChanged ? AudioUpdate::PREPARE_SCENE : AudioUpdate::SYNC;
}

/// 素材準備が必要な場合は音声を開始し、通常のフレームでは再生状態を同期する。
inline bool UpdateAudio(SceneRenderer &renderer, SceneAudioPlayer &audio,
                        const CameraPose &camera, AudioUpdate update, bool paused,
                        const SceneAudioActions &actions, std::string &error,
                        SceneObjectId *invalidObject) {
	if (update == AudioUpdate::PREPARE_SCENE)
		return PrepareScene(renderer, audio, camera, paused, actions, error, invalidObject);
	return audio.Update(camera, paused, error, invalidObject, actions);
}
}
