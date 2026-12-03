#include "animation/TransformAnimationInspector.h"
#include "graphics/ui/ImGuiSystem.h"
#include "history/EditorHistory.h"
#include "math/TransformUtils.h"
#include "scene/SceneObject.h"
#include <algorithm>
#include <cmath>
#include <format>
#include <imgui.h>
#include <limits>

namespace {
void ApplyField(EditorHistory &history, SceneObjectId id, SceneObject &object,
                const TransformAnimationComponent &edited, bool valueChanged,
                bool &changed) {
	const bool begin =
	    !ImGui::IsItemActivated() || history.BeginTransformAnimation(id);
	if (begin && valueChanged && edited.IsValid() &&
	    edited != *object.transformAnimation &&
	    (history.IsEditing() || history.BeginTransformAnimation(id))) {
		object.transformAnimation = edited;
		changed = true;
	}
	if (ImGui::IsItemDeactivated() && !ImGui::IsAnyItemActive())
		history.CommitEdit();
}

template <class Option, class Save>
void DrawOption(const ImGuiSystem &ui, const char *label, Option &option,
                const char *const (&names)[3], const Save &save) {
	const int current = static_cast<int>(option);
	if (!ImGui::BeginCombo(label, current >= 0 && current < 3
	                                  ? names[current] : "Invalid")) {
		return;
	}
	for (int i = 0; i < 3; ++i) {
		if (ui.Selectable(names[i], static_cast<int>(option) == i)) {
			option = static_cast<Option>(i);
			save();
		}
	}
	ImGui::EndCombo();
}

template <class Apply>
std::size_t DrawKeys(const ImGuiSystem &ui, TransformAnimationComponent &edited,
                     const Apply &apply) {
	std::size_t remove = edited.keys.size();

	if (ImGui::BeginChild("AnimationKeys", {0, 300}, ImGuiChildFlags_Borders)) {
		for (std::size_t i = 0; i < edited.keys.size(); ++i) {
			ImGui::PushID(static_cast<int>(i));
			auto &key = edited.keys[i];
			ImGui::SeparatorText(std::format("Key {}", i).c_str());
			ImGui::BeginDisabled(i == 0);
			const float minimum =
			    i ? std::nextafter(edited.keys[i - 1].seconds,
			                       std::numeric_limits<float>::infinity())
			      : 0;
			const float maximum =
			    i + 1 < edited.keys.size()
			        ? std::nextafter(edited.keys[i + 1].seconds,
			                         -std::numeric_limits<float>::infinity())
			        : TransformAnimationComponent::kMaximumSeconds;
			apply(ImGui::DragFloat("Seconds", &key.seconds, .01f, minimum,
			                       maximum, "%.4f",
			                       ImGuiSliderFlags_AlwaysClamp));
			ImGui::EndDisabled();
			if (i > 0 && edited.keys.size() > 2) {
				ImGui::SetItemTooltip("Right-click to remove this key.");
				if (ImGui::BeginPopupContextItem("AnimationKeyActions")) {
					if (ui.MenuItem("Remove Key"))
						remove = i;
					ImGui::EndPopup();
				}
			}
			apply(ImGui::DragFloat3(
			    "Position Offset", &key.offset.translation.x, .05f,
			    -TransformAnimationComponent::kMaximumOffset,
			    TransformAnimationComponent::kMaximumOffset, "%.3f",
			    ImGuiSliderFlags_AlwaysClamp));
			auto radians = TransformUtils::RotationToEuler(key.offset.rotation);
			float angles[]{DirectX::XMConvertToDegrees(radians.x),
			               DirectX::XMConvertToDegrees(radians.y),
			               DirectX::XMConvertToDegrees(radians.z)};
			const bool rotationChanged =
			    ImGui::DragFloat3("Rotation Offset", angles, .5f, -360, 360,
			                      "%.2f", ImGuiSliderFlags_AlwaysClamp);
			if (rotationChanged)
				key.offset.rotation = TransformUtils::RotationFromEuler(
				    {DirectX::XMConvertToRadians(angles[0]),
				     DirectX::XMConvertToRadians(angles[1]),
				     DirectX::XMConvertToRadians(angles[2])});
			apply(rotationChanged);
			apply(ImGui::DragFloat3("Scale Multiplier", &key.offset.scale.x,
			                        .01f,
			                        -TransformAnimationComponent::kMaximumScale,
			                        TransformAnimationComponent::kMaximumScale,
			                        "%.3f", ImGuiSliderFlags_AlwaysClamp));
			ImGui::PopID();
		}
	}

	ImGui::EndChild();
	return remove;
}
} // namespace

bool TransformAnimationInspector::Draw(const ImGuiSystem &ui, SceneObjectId id,
                                       SceneObject &object,
                                       EditorHistory &history) const {
	if (!object.transformAnimation)
		return false;
	const bool open = ui.CollapsingHeader("Transform Animation");
	ImGui::SetItemTooltip("Right-click to remove Transform Animation.");
	if (ImGui::BeginPopupContextItem("TransformAnimationActions")) {
		const bool remove = ui.MenuItem("Remove Transform Animation");
		ImGui::EndPopup();
		if (remove)
			return history.SetTransformAnimation(id, std::nullopt);
	}
	if (!open)
		return false;
	const auto scope = std::to_string(id);
	ImGui::PushID(scope.c_str());
	ImGui::PushID("TransformAnimationInspector");
	bool changed = false;
	auto edited = *object.transformAnimation;
	const auto apply = [&](bool valueChanged) {
		ApplyField(history, id, object, edited, valueChanged, changed);
	};
	const auto save = [&] {
		changed |= history.SetTransformAnimation(id, edited);
	};
	DrawOption(ui, "Playback", edited.mode, {"Once", "Loop", "Ping Pong"}, save);
	DrawOption(ui, "Interpolation", edited.interpolation,
	           {"Linear", "Smooth", "Step"}, save);
	apply(ImGui::DragFloat("Animation Speed", &edited.speed, .01f, .01f,
	                       TransformAnimationComponent::kMaximumSpeed, "%.2f",
	                       ImGuiSliderFlags_AlwaysClamp));
	if (ImGui::Checkbox("Play On Start", &edited.playOnStart))
		changed |= history.SetTransformAnimation(id, edited);
	const std::size_t remove = DrawKeys(ui, edited, apply);

	if (remove < edited.keys.size()) {
		edited.keys.erase(edited.keys.begin() +
		                  static_cast<std::ptrdiff_t>(remove));
		changed |= history.SetTransformAnimation(id, edited);
	}

	ui.BeginDisabled(
	    edited.keys.size() >= TransformAnimationComponent::kMaximumKeys ||
	    edited.GetDuration() >= TransformAnimationComponent::kMaximumSeconds);
	if (ui.Button("Add Key")) {
		auto key = edited.keys.back();
		key.seconds = (std::min)(TransformAnimationComponent::kMaximumSeconds,
		                         key.seconds + 1);
		edited.keys.push_back(key);
		changed |= history.SetTransformAnimation(id, edited);
	}

	ui.EndDisabled();
	ImGui::PopID();
	ImGui::PopID();
	return changed;
}

void TransformAnimationInspector::DrawReadOnly(
    const ImGuiSystem &ui, const SceneObject &object) const {
	if (!object.transformAnimation ||
	    !ui.CollapsingHeader("Transform Animation"))
		return;
	const auto &animation = *object.transformAnimation;
	ui.Text(std::format("Keys: {}", animation.keys.size()));
	ui.Text(std::format("Duration: {:.3f} s", animation.GetDuration()));
	ui.Text(std::format("Speed: {:.2f}", animation.speed));
}
