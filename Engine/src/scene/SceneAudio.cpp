#include "scene/SceneAudio.h"
#include "audio/AudioSystem.h"

#include "../audio/SpatialAudio.h"
#include "graphics/camera/Camera.h"
#include "scene/Scene.h"
#include "scene/SceneActivity.h"
#include "scene/SceneHierarchy.h"
#include <exception>
#include <format>
#include <stdexcept>
#include <utility>

namespace {
/// <summary>
/// 親子合成後の位置と、拡縮を含まない回転から受信姿勢を作る
/// </summary>
/// <param name="world">有効なワールド変形</param>
/// <returns>左手座標系の受信姿勢</returns>
AudioListenerPose FromWorld(const SceneWorldTransform &world) {
	using namespace DirectX;
	AudioListenerPose result;
	result.position = world.GetPosition();
	const auto rotation = XMLoadFloat4(&world.rotation);
	XMStoreFloat3(&result.forward,
	              XMVector3Rotate(XMVectorSet(0, 0, 1, 0), rotation));
	XMStoreFloat3(&result.up,
	              XMVector3Rotate(XMVectorSet(0, 1, 0, 0), rotation));
	return result;
}

AudioListenerPose FromCamera(const CameraPose &camera) {
	Camera checked;
	if (!checked.SetPose(camera))
		throw std::runtime_error(
		    "The fallback audio listener camera is invalid.");
	using namespace DirectX;
	AudioListenerPose result;
	result.position = camera.position;
	const auto front = XMVector3Normalize(XMVectorSubtract(
	    XMLoadFloat3(&camera.target), XMLoadFloat3(&camera.position)));
	const auto right = XMVector3Normalize(
	    XMVector3Cross(XMLoadFloat3(&camera.up), front));
	XMStoreFloat3(&result.forward, front);
	XMStoreFloat3(&result.up, XMVector3Cross(front, right));
	return result;
}

void CollectSource(SceneObjectId id, const SceneObject &object,
                   const SceneHierarchy::WorldTransforms &transforms,
                   SceneAudioFrame &frame) {
	if (!object.audioSource)
		return;
	const auto &source = *object.audioSource;
	if (!source.IsValid())
		throw std::runtime_error(
		    "Audio Source settings or WAV reference are invalid.");
	if (source.clipPath.empty())
		return;
	SceneAudioSource item{
	    .id = id,
	    .clipPath = source.clipPath,
	    .playback = {.volume = source.volume, .loop = source.loop, .spatial = source.spatial},
	    .playOnStart = source.playOnStart,
	};
	if (source.spatial) {
		item.playback.emitter = {
		    .position = transforms.at(id).GetPosition(),
		    .minDistance = source.minDistance,
		    .maxDistance = source.maxDistance,
		};
	}
	frame.sources.push_back(std::move(item));
}

void ValidateCollectedAudio(const SceneAudioFrame &frame, SceneObjectId &current) {
	if (!frame.listener.IsValid())
		throw std::runtime_error("Audio Listener world pose is invalid.");
	std::size_t playOnStartCount = 0;

	for (const auto &source : frame.sources) {
		current = source.id;
		if (source.playOnStart &&
		    ++playOnStartCount > AudioSystem::kMaximumVoices)
			throw std::runtime_error(std::format(
			    "At most {} Audio Sources may Play on Start at once.",
			    AudioSystem::kMaximumVoices));
		if (source.playback.spatial &&
		    !SpatialAudio::CanCalculate(frame.listener,
		                                source.playback.emitter)) {
			throw std::runtime_error("Audio Source distance from the "
			                         "listener cannot be represented.");
		}
	}
}
} // namespace

bool SceneAudio::Collect(const Scene &scene, const CameraPose &camera,
                         SceneAudioFrame &frame, std::string &error,
                         SceneObjectId *invalidObject) {
	if (invalidObject)
		*invalidObject = 0;

	try {
		SceneHierarchy::WorldTransforms transforms;
		SceneActivity::States active;

		if (!SceneActivity::BuildStatesAndWorldTransforms(scene, active, transforms)) {
			throw std::runtime_error(
			    "Audio source or listener hierarchy is invalid.");
		}
		return Collect(scene, camera, transforms, active, frame, error,
		               invalidObject);
	} catch (const std::exception &exception) {
		error = exception.what();
		return false;
	}
}

bool SceneAudio::Collect(const Scene &scene, const CameraPose &camera,
                         const SceneHierarchy::WorldTransforms &transforms,
                         const SceneActivity::States &active,
                         SceneAudioFrame &frame, std::string &error,
                         SceneObjectId *invalidObject) {
	error.clear();
	if (invalidObject)
		*invalidObject = 0;
	SceneObjectId current = 0;

	try {
		SceneAudioFrame next;
		SceneObjectId listenerObject = 0;
		bool hasPreferredListener = false;

		for (const auto &[id, object] : scene.GetObjects()) {
			if ((!object.audioListener && !object.audioSource) || !active.at(id))
				continue;
			current = id;

			// 最初の有効なリスナーを候補にし、最初の優先リスナーで確定する。
			if (const auto &listener = object.audioListener;
			    listener && !hasPreferredListener &&
			    (listenerObject == 0 || listener->preferred)) {
				listenerObject = id;
				hasPreferredListener = listener->preferred;
			}

			CollectSource(id, object, transforms, next);
		}

		current = listenerObject;
		if (listenerObject) {
			next.listener = FromWorld(transforms.at(listenerObject));
		} else if (!next.sources.empty()) {
			next.listener = FromCamera(camera);
		}

		ValidateCollectedAudio(next, current);

		frame = std::move(next);
		return true;
	} catch (const std::exception &exception) {
		error = exception.what();
		if (invalidObject)
			*invalidObject = current;
		return false;
	}
}
