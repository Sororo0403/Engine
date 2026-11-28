#include "scene/SceneAudioPlayer.h"

#include "audio/AudioClipManager.h"
#include "scene/Scene.h"
#include <exception>
#include <format>
#include <utility>

namespace {
using AudioRequests = std::map<SceneObjectId, SceneAudioAction::Operation>;

bool CollectAudioRequests(const Scene &scene, const SceneAudioActions &actions,
                          AudioRequests &requested, SceneObjectId &current,
                          std::string &error) {
	for (const auto &action : actions.commands) {
		current = action.target;
		const auto *target = scene.FindObject(action.target);

		if (!action.IsValid() || !target || !target->audioSource) {
			error = "Scene audio actions require a valid operation and "
			        "an existing Audio Source target.";
			return false;
		}

		requested[action.target] = action.operation;
	}
	return true;
}
}

SceneAudioPlayer::SceneAudioPlayer(const Scene &scene, AudioClipManager &clips,
                                   AudioSystem &audio)
    : scene_(scene), clips_(clips), audio_(audio) {
}

SceneAudioPlayer::~SceneAudioPlayer() {
	Stop();
}

bool SceneAudioPlayer::Start(const CameraPose &camera, bool paused,
                             std::string &error, SceneObjectId *invalidObject,
                             const SceneAudioActions &actions) {
	return Synchronize(camera, paused, true, error, invalidObject, actions);
}

bool SceneAudioPlayer::Update(const CameraPose &camera, bool paused,
                              std::string &error, SceneObjectId *invalidObject,
                              const SceneAudioActions &actions) {
	if (!actionRevision_) {
		error = "Start scene audio before updating it.";
		if (invalidObject)
			*invalidObject = 0;
		return false;
	}

	return Synchronize(camera, paused, false, error, invalidObject, actions);
}

bool SceneAudioPlayer::LoadEntry(const SceneAudioSource &source, Entry &entry,
                                 std::string &error) {
	entry.clipPath = source.clipPath;
	entry.loop = source.playback.loop;
	entry.spatial = source.playback.spatial;
	entry.clip = clips_.Load(source.clipPath, error);
	if (!entry.clip) {
		error = std::format("Audio Source object ID {}: {}", source.id, error);
		return false;
	}
	if (entry.spatial && entry.clip.GetChannels() != 1) {
		error = "Spatial Audio Source needs a mono WAV clip.";
		return false;
	}
	entry.pending = source.playOnStart;
	return true;
}

bool SceneAudioPlayer::UpdatePlayback(AudioPlaybackHandle handle, float volume,
                                      bool paused, std::string &error) {
	if (!handle)
		return true;

	// 音量変更と一時停止の反映中に自然終了した音は、そのまま終了として扱う。
	if (!audio_.SetVolume(handle, volume) &&
	    audio_.GetState(handle) != AudioPlaybackState::STOPPED) {
		error = "The scene Audio Source volume could not be applied.";
		return false;
	}
	if (!(paused ? audio_.Pause(handle) : audio_.Resume(handle)) &&
	    audio_.GetState(handle) != AudioPlaybackState::STOPPED) {
		error = "The scene Audio Source could not pause or resume.";
		return false;
	}
	return true;
}

bool SceneAudioPlayer::UpdateSpatialState(const SceneAudioFrame &frame,
                                          std::string &error) {
	std::vector<AudioEmitterChange> changes;

	for (const auto &source : frame.sources) {
		auto &entry = entries_.at(source.id);

		if (!audio_.IsAvailable()) {
			if (entry.handle) {
				audio_.Stop(entry.handle);
				entry.handle = {};
				entry.pending = true;
			}

			continue;
		}

		if (entry.handle && audio_.GetState(entry.handle) == AudioPlaybackState::STOPPED) {
			audio_.Stop(entry.handle);
			entry.handle = {};
		}

		if (entry.handle && source.playback.spatial)
			changes.push_back({entry.handle, source.playback.emitter});
	}

	if (!audio_.SetSpatialState(frame.listener, changes)) {
		error = "The scene audio listener and emitter poses could not be "
		        "applied.";
		return false;
	}
	return true;
}

bool SceneAudioPlayer::UpdateSources(const SceneAudioFrame &frame, bool paused,
                                     std::string &error, SceneObjectId &current,
                                     SceneObjectId *invalidObject) {
	for (const auto &source : frame.sources) {
		current = source.id;
		auto &entry = entries_.at(source.id);

		if (entry.pending && audio_.IsAvailable()) {
			auto settings = source.playback;
			settings.startPaused = paused;
			entry.handle = audio_.Play(entry.clip, settings, error);

			if (!entry.handle) {
				if (invalidObject)
					*invalidObject = current;
				Stop();
				return false;
			}

			entry.pending = false;
			continue;
		}

		if (!UpdatePlayback(entry.handle, source.playback.volume, paused, error)) {
			if (invalidObject)
				*invalidObject = current;
			return false;
		}
	}
	return true;
}

bool SceneAudioPlayer::PrepareEntries(const SceneAudioFrame &frame, bool restart,
                                      std::map<SceneObjectId, Entry> &next,
                                      SceneObjectId &current, std::string &error) {
	for (const auto &source : frame.sources) {
		current = source.id;
		const auto old = entries_.find(source.id);
		if (!restart && old != entries_.end() &&
		    old->second.clipPath == source.clipPath &&
		    old->second.loop == source.playback.loop &&
		    old->second.spatial == source.playback.spatial) {
			next.emplace(source.id, old->second);
			continue;
		}

		Entry entry;
		if (!LoadEntry(source, entry, error)) {
			return false;
		}

		next.emplace(source.id, std::move(entry));
	}
	return true;
}

void SceneAudioPlayer::ReplaceEntries(std::map<SceneObjectId, Entry> &next) {
	for (const auto &[id, entry] : entries_) {
		const auto kept = next.find(id);
		if (kept == next.end() || kept->second.handle != entry.handle)
			audio_.Stop(entry.handle);
	}
	entries_.swap(next);
}

bool SceneAudioPlayer::Synchronize(const CameraPose &camera, bool paused,
                                   bool restart, std::string &error,
                                   SceneObjectId *invalidObject,
                                   const SceneAudioActions &actions) {
	SceneAudioFrame frame;
	if (!SceneAudio::Collect(scene_, camera, frame, error, invalidObject))
		return false;

	SceneObjectId current = 0;

	try {
		if (!restart && actionRevision_ &&
		    actions.revision < *actionRevision_) {
			error =
			    "Use the latest simulation audio actions when synchronizing "
			    "scene audio.";
			return false;
		}

		AudioRequests requested;

		if (restart || !actionRevision_ ||
		    actions.revision != *actionRevision_) {
			if (!CollectAudioRequests(scene_, actions, requested, current, error)) {
				if (invalidObject)
					*invalidObject = current;
				return false;
			}
		}

		std::map<SceneObjectId, Entry> next;

		if (!PrepareEntries(frame, restart, next, current, error)) {
			if (invalidObject)
				*invalidObject = current;
			return false;
		}

		// 先に最終要求を候補へ反映し、同じ更新内で停止する音を一瞬でも開始しない。
		for (const auto &[id, operation] : requested) {
			if (const auto found = next.find(id); found != next.end()) {
				found->second.handle = {};
				found->second.pending =
				    operation == SceneAudioAction::Operation::PLAY;
			}
		}

		ReplaceEntries(next);
		if (!UpdateSpatialState(frame, error))
			return false;

		if (!UpdateSources(frame, paused, error, current, invalidObject))
			return false;

		actionRevision_ = actions.revision;
		return true;
	} catch (const std::exception &exception) {
		error = std::format("Scene audio object ID {}: {}", current,
		                    exception.what());
		if (invalidObject)
			*invalidObject = current;
		return false;
	}
}

void SceneAudioPlayer::Stop() {
	for (const auto &[id, entry] : entries_)
		audio_.Stop(entry.handle);
	entries_.clear();
	actionRevision_.reset();
}
