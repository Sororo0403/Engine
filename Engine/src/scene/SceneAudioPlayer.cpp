#include "scene/SceneAudioPlayer.h"

#include "audio/AudioClipManager.h"
#include "scene/Scene.h"
#include <exception>
#include <format>
#include <utility>

namespace {
bool ValidateAudioRequests(const Scene &scene, const SceneAudioActions &actions,
                           SceneObjectId &current, std::string &error) {
	for (const auto &action : actions.commands) {
		current = action.target;
		const auto *target = scene.FindObject(action.target);

		if (!action.IsValid() || !target || !target->audioSource) {
			error = "Scene audio actions require a valid operation and "
			        "an existing Audio Source target.";
			return false;
		}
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
	return Synchronize(camera, paused, SynchronizeMode::START, error, invalidObject, actions);
}

bool SceneAudioPlayer::Update(const CameraPose &camera, bool paused,
                              std::string &error, SceneObjectId *invalidObject,
                              const SceneAudioActions &actions) {
	return Synchronize(camera, paused, SynchronizeMode::UPDATE, error, invalidObject, actions);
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

void SceneAudioPlayer::ReleasePlayback(Entry &entry) {
	audio_.Stop(entry.handle);
	entry.handle = {};
}

bool SceneAudioPlayer::UpdateSpatialState(const SceneAudioFrame &frame,
                                          std::string &error) {
	std::vector<AudioEmitterChange> changes;

	for (const auto &source : frame.sources) {
		auto &entry = entries_.at(source.id);

		if (!audio_.IsAvailable()) {
			if (entry.handle) {
				ReleasePlayback(entry);
				// デバイスが復帰したら、この音源を再生し直す。
				entry.pending = true;
			}

			continue;
		}

		if (entry.handle && audio_.GetState(entry.handle) == AudioPlaybackState::STOPPED) {
			ReleasePlayback(entry);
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
                                     std::string &error, SceneObjectId &current) {
	for (const auto &source : frame.sources) {
		current = source.id;
		auto &entry = entries_.at(source.id);

		if (!entry.pending || !audio_.IsAvailable()) {
			if (!UpdatePlayback(entry.handle, source.playback.volume, paused, error))
				return false;
			continue;
		}

		auto settings = source.playback;
		settings.startPaused = paused;
		entry.handle = audio_.Play(entry.clip, settings, error);
		if (!entry.handle) {
			Stop();
			return false;
		}
		entry.pending = false;
	}
	return true;
}

bool SceneAudioPlayer::PrepareEntries(const SceneAudioFrame &frame, bool restart,
                                      std::map<SceneObjectId, Entry> &next,
                                      SceneObjectId &current, std::string &error) {
	for (const auto &source : frame.sources) {
		current = source.id;
		const auto old = restart ? entries_.end() : entries_.find(source.id);
		// 音量や位置は再生中に更新できるため、引き継ぎの判定には含めない。
		const bool canReusePlayback = old != entries_.end() &&
		    old->second.clipPath == source.clipPath &&
		    old->second.loop == source.playback.loop &&
		    old->second.spatial == source.playback.spatial;
		if (canReusePlayback) {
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

void SceneAudioPlayer::CommitEntries(std::map<SceneObjectId, Entry> &next) {
	for (auto &[id, entry] : entries_) {
		const auto kept = next.find(id);
		if (kept == next.end() || kept->second.handle != entry.handle)
			ReleasePlayback(entry);
	}
	entries_.swap(next);
}

void SceneAudioPlayer::ApplyPlaybackRequests(const SceneAudioActions &actions,
                                             std::map<SceneObjectId, Entry> &next) {
	// 再生開始前に要求を順に反映し、各音源には最後の要求を残す。
	for (const auto &action : actions.commands) {
		if (const auto found = next.find(action.target); found != next.end()) {
			// 候補からハンドルを外す。現在の再生は一覧を確定するときに停止する。
			found->second.handle = {};
			found->second.pending = action.operation == SceneAudioAction::Operation::PLAY;
		}
	}
}

bool SceneAudioPlayer::Synchronize(const CameraPose &camera, bool paused,
                                   SynchronizeMode mode, std::string &error,
                                   SceneObjectId *invalidObject,
                                   const SceneAudioActions &actions) {
	const bool restart = mode == SynchronizeMode::START;
	if (!restart && !lastSynchronizedActionRevision_) {
		error = "Start scene audio before updating it.";
		if (invalidObject)
			*invalidObject = 0;
		return false;
	}

	SceneAudioFrame frame;
	if (!SceneAudio::Collect(scene_, camera, frame, error, invalidObject))
		return false;

	SceneObjectId current = 0;
	const auto failAtCurrentSource = [&] {
		if (invalidObject)
			*invalidObject = current;
		return false;
	};

	try {
		if (!restart && actions.revision < *lastSynchronizedActionRevision_) {
			error =
			    "Use the latest simulation audio actions when synchronizing "
			    "scene audio.";
			return false;
		}

		const bool shouldApplyCommands = restart || lastSynchronizedActionRevision_ != actions.revision;
		if (shouldApplyCommands && !ValidateAudioRequests(scene_, actions, current, error))
			return failAtCurrentSource();

		std::map<SceneObjectId, Entry> next;

		if (!PrepareEntries(frame, restart, next, current, error))
			return failAtCurrentSource();

		if (shouldApplyCommands) {
			ApplyPlaybackRequests(actions, next);
		}

		CommitEntries(next);
		if (!UpdateSpatialState(frame, error))
			return false;

		if (!UpdateSources(frame, paused, error, current))
			return failAtCurrentSource();

		lastSynchronizedActionRevision_ = actions.revision;
		return true;
	} catch (const std::exception &exception) {
		error = std::format("Scene audio object ID {}: {}", current,
		                    exception.what());
		return failAtCurrentSource();
	}
}

void SceneAudioPlayer::Stop() {
	for (auto &[id, entry] : entries_)
		ReleasePlayback(entry);
	entries_.clear();
	lastSynchronizedActionRevision_.reset();
}
