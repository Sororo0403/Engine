#include "gameplay/FollowTargetPicker.h"

#include "gameplay/SceneCameraUtils.h"
#include "graphics/ui/ImGuiSystem.h"
#include "scene/Scene.h"
#include <algorithm>
#include <imgui.h>
#include <string_view>

namespace {
/// <summary>
/// ASCII英字の大文字・小文字を区別せず、表示名とIDの部分一致を確認する
/// </summary>
/// <param name="label">検索する表示文字列</param>
/// <param name="query">入力した検索文字列。空の場合は全件に一致する</param>
/// <returns>true:一致 false:不一致</returns>
bool Matches(std::string_view label, std::string_view query) {
	const auto lower = [](unsigned char value) {
		return value >= 'A' && value <= 'Z' ? value + ('a' - 'A') : value;
	};

	return query.empty() ||
	       std::search(label.begin(), label.end(), query.begin(), query.end(),
	                   [&](unsigned char a, unsigned char b) {
		                   return lower(a) == lower(b);
	                   }) != label.end();
}

std::optional<SceneObjectId> DrawTargetOptions(const Scene &scene, SceneObjectId owner,
                                               SceneObjectId current, std::string_view search) {
	std::optional<SceneObjectId> chosen;
	if (current != 0 && ImGui::Selectable("None###NoFollowTarget")) {
		chosen = 0;
	}

	bool found = false;

	for (const auto &[id, object] : scene.GetObjects()) {
		const auto display =
		    (object.name.empty() ? std::string{"Object"} : object.name) +
		    " (ID " + std::to_string(id) + ")";

		if (!Matches(display, search) ||
		    !SceneCameraUtils::CanSetFollowTarget(scene, owner, id)) {
			continue;
		}

		found = true;
		const auto label = display + "###" + std::to_string(id);

		if (ImGui::Selectable(label.c_str(), current == id)) {
			chosen = id;
		}
	}

	if (!found) {
		ImGui::TextDisabled("No matching follow targets.");
	}
	return chosen;
}
} // namespace

std::optional<SceneObjectId> FollowTargetPicker::Draw(const ImGuiSystem &ui,
                                                      const Scene &scene,
                                                      SceneObjectId owner,
                                                      SceneObjectId current) {
	if (!scene.Contains(owner)) {
		return std::nullopt;
	}
	if (current == 0 && scene.GetObjects().size() == 1) {
		ImGui::TextDisabled("Add another object to choose a follow target.");
		return std::nullopt;
	}

	const auto *target = scene.FindObject(current);
	const auto preview =
	    current == owner ? std::string{"Invalid target (self)"}
	    : target ? (target->name.empty() ? std::string{"Object"} : target->name) +
	                 " (ID " + std::to_string(current) + ")"
	    : current == 0 ? std::string{"None"}
	                   : "Missing target (ID " + std::to_string(current) + ")";
	const auto scope = std::to_string(owner);
	ImGui::PushID(scope.c_str());
	std::optional<SceneObjectId> chosen;

	if (ImGui::BeginCombo("Target", preview.c_str(),
	                      ImGuiComboFlags_HeightLarge)) {
		if (ImGui::IsWindowAppearing()) {
			search_.clear();
			ImGui::SetKeyboardFocusHere();
		}

		ui.InputText("Search", search_);

		chosen = DrawTargetOptions(scene, owner, current, search_);

		ImGui::EndCombo();
	}

	if (!target || current == owner)
		ImGui::SetItemTooltip("Choose another object in this scene before Play.");
	ImGui::PopID();
	return chosen;
}

void FollowTargetPicker::Clear() noexcept {
	search_.clear();
}
