#include "audio/AudioInspector.h"

#include "assets/AssetDatabase.h"
#include "assets/AssetDragDrop.h"
#include "audio/WaveReader.h"
#include "graphics/ui/ImGuiSystem.h"
#include "history/EditorHistory.h"
#include "platform/windows/PathUtils.h"
#include "scene/SceneObject.h"
#include <algorithm>
#include <cmath>
#include <format>
#include <imgui.h>
#include <limits>
#include <span>

namespace {
/// <summary>
/// 音声の参照と、空間配置時のモノラル制約を割り当て前に確認する
/// </summary>
/// <param name="source">変更後の音源</param>
/// <param name="error">失敗理由。成功時は空</param>
/// <returns>true:割り当て可能 false:読み込み失敗または空間音声に未対応</returns>
bool ValidateClip(const AudioSourceComponent &source, std::string &error) {
	error.clear();
	if (source.clipPath.empty())
		return true;
	WaveData wave;
	if (!WaveReader::Load(source.clipPath, wave, error))
		return false;
	if (source.spatial && wave.channels != 1) {
		error = "Spatial audio requires a mono WAV clip.";
		return false;
	}

	return true;
}

void DrawClipActions(const ImGuiSystem &ui, const std::filesystem::path &clipPath,
                     bool hasChoices, std::filesystem::path &revealPath) {
	if (!clipPath.empty()) {
		ImGui::SetItemTooltip("Drop audio here or right-click to show the clip in Assets.");
		if (ImGui::BeginPopupContextItem("AudioClipActions")) {
			if (ui.MenuItem("Show in Assets"))
				revealPath = clipPath;
			ImGui::EndPopup();
		}
	} else if (hasChoices) {
		ImGui::SetItemTooltip("Drop audio here or choose a clip from the list.");
	}
}

bool DrawClipField(const ImGuiSystem &ui, SceneObjectId id,
                   SceneObject &object, EditorHistory &history,
                   const AssetDatabase *assets,
                   std::filesystem::path &revealPath, std::string &error) {
	bool changed = false;
	const auto clips = assets ? std::span<const std::filesystem::path>{assets->GetAudioClips()}
	                          : std::span<const std::filesystem::path>{};
	const auto assign = [&](const std::filesystem::path &path) {
		auto value = *object.audioSource;
		value.clipPath = path;
		if (ValidateClip(value, error))
			changed |= history.SetAudioSource(id, std::move(value));
	};
	const bool showClipField = !object.audioSource->clipPath.empty() || !clips.empty();
	if (showClipField && ImGui::BeginCombo(
	        "Audio Clip",
	        object.audioSource->clipPath.empty()
	            ? "None"
	            : PathUtils::ToUtf8(object.audioSource->clipPath.filename()).c_str())) {
		if (ImGui::Selectable("None", object.audioSource->clipPath.empty()))
			assign({});
		for (const auto &path : clips) {
			const auto text = PathUtils::ToUtf8(
			    path.lexically_relative(assets->GetRootDirectory()));
			if (ImGui::Selectable(text.c_str(), path == object.audioSource->clipPath))
				assign(path);
		}

		ImGui::EndCombo();
	}
	if (showClipField) {
		if (const auto dropped = AssetDragDrop::AcceptTarget(AssetDragDrop::Kind::AUDIO);
		    !dropped.empty()) {
			assign(dropped);
		}
	}
	DrawClipActions(ui, object.audioSource->clipPath, !clips.empty(), revealPath);
	return changed;
}

void ApplyPlaybackField(SceneObjectId id, SceneObject &object,
                        EditorHistory &history, const AudioSourceComponent &edited,
                        bool valueChanged, bool &changed) {
	const bool begin =
	    !ImGui::IsItemActivated() || history.BeginAudioSource(id);
	if (begin && valueChanged && edited.IsValid() &&
	    edited != *object.audioSource &&
	    (history.IsEditing() || history.BeginAudioSource(id))) {
		object.audioSource = edited;
		changed = true;
	}
	if (ImGui::IsItemDeactivated() && !ImGui::IsAnyItemActive())
		history.CommitEdit();
}

bool DrawPlaybackFields(SceneObjectId id, SceneObject &object,
                        EditorHistory &history, std::string &error) {
	bool changed = false;
	auto edited = *object.audioSource;
	const auto continuous = [&](bool valueChanged) {
		ApplyPlaybackField(id, object, history, edited, valueChanged, changed);
	};
	continuous(ImGui::DragFloat("Volume", &edited.volume, .01f, 0,
	                            AudioPlaybackSettings::kMaximumVolume,
	                            "%.2f", ImGuiSliderFlags_AlwaysClamp));
	if (!edited.clipPath.empty()) {
		if (ImGui::Checkbox("Loop", &edited.loop))
			changed |= history.SetAudioSource(id, edited);
		if (ImGui::Checkbox("Play on Start", &edited.playOnStart))
			changed |= history.SetAudioSource(id, edited);
	}
	if (ImGui::Checkbox("Spatial", &edited.spatial)) {
		if (!edited.spatial || ValidateClip(edited, error))
			changed |= history.SetAudioSource(id, edited);
		else
			edited = *object.audioSource;
	}

	if (edited.spatial && ImGui::TreeNode("Attenuation Distances")) {
		continuous(ImGui::DragFloat("Min Distance", &edited.minDistance, .05f,
		                            0, std::nextafter(edited.maxDistance, 0.f),
		                            "%.3f", ImGuiSliderFlags_AlwaysClamp));
		continuous(ImGui::DragFloat(
		    "Max Distance", &edited.maxDistance, .1f,
		    (std::max)(.001f, std::nextafter(
		                          edited.minDistance,
		                          (std::numeric_limits<float>::infinity)())),
		    AudioEmitterSettings::kMaximumDistance, "%.3f",
		    ImGuiSliderFlags_AlwaysClamp));
		ImGui::TreePop();
	}
	return changed;
}
} // namespace

bool AudioInspector::Draw(const ImGuiSystem &ui, SceneObjectId id,
                          SceneObject &object, EditorHistory &history,
                          const AssetDatabase *assets,
                          std::filesystem::path &revealPath) {
	if (objectId_ != id) {
		Clear();
		objectId_ = id;
	}

	const auto scope = std::to_string(id);
	ImGui::PushID(scope.c_str());
	ImGui::PushID("AudioInspector");
	bool changed = false;

	bool sourceOpen = false;
	if (object.audioSource) {
		sourceOpen = ui.CollapsingHeader("Audio Source");
		ImGui::SetItemTooltip("Right-click to remove Audio Source.");
		if (ImGui::BeginPopupContextItem("AudioSourceActions")) {
			const bool remove = ui.MenuItem("Remove Audio Source");
			ImGui::EndPopup();
			if (remove) {
				error_.clear();
				changed |= history.SetAudioSource(id, std::nullopt);
				sourceOpen = false;
			}
		}
	}
	if (sourceOpen) {
		changed |= DrawClipField(ui, id, object, history, assets, revealPath, error_);
		changed |= DrawPlaybackFields(id, object, history, error_);
		if (!error_.empty())
			ImGui::TextWrapped("%s", error_.c_str());
	}

	bool listenerOpen = false;
	if (object.audioListener) {
		listenerOpen = ui.CollapsingHeader("Audio Listener");
		ImGui::SetItemTooltip("Right-click for audio listener actions.");
		if (ImGui::BeginPopupContextItem("AudioListenerActions")) {
			const bool remove = ui.MenuItem("Remove Audio Listener");
			ImGui::EndPopup();
			if (remove) {
				changed |= history.SetAudioListener(id, std::nullopt);
				listenerOpen = false;
			}
		}
	}
	if (listenerOpen) {
		auto listener = *object.audioListener;
		if (ui.Checkbox("Preferred Listener", listener.preferred))
			changed |= history.SetAudioListener(id, listener);
		ImGui::SetItemTooltip("Use this listener for spatial audio while it is active.");
	}

	ImGui::PopID();
	ImGui::PopID();
	return changed;
}

void AudioInspector::DrawReadOnly(const ImGuiSystem &ui,
                                  const SceneObject &object) const {
	if (object.audioSource) {
		const auto &v = *object.audioSource;
		if (v.clipPath.empty()) {
			ui.Text("Audio Source (no clip)");
		} else if (ui.CollapsingHeader("Audio Source")) {
			ui.Text(PathUtils::ToUtf8(v.clipPath));
			ui.Text(std::format("Volume: {:.3f} | Loop: {} | Play on Start: {}",
			                    v.volume, v.loop ? "Yes" : "No",
			                    v.playOnStart ? "Yes" : "No"));
			if (v.spatial) {
				ui.Text(std::format("Spatial | Distance: {:.3f} - {:.3f}",
				                    v.minDistance, v.maxDistance));
			}
		}
	}

	if (object.audioListener)
		ui.Text("Audio Listener");
}

void AudioInspector::Clear() {
	objectId_ = 0;
	error_.clear();
}
