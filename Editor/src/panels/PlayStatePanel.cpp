#include "panels/PlayStatePanel.h"

#include "gameplay/EditorPlaySession.h"
#include "graphics/ui/ImGuiSystem.h"
#include "platform/windows/PathUtils.h"
#include <format>
#include <imgui.h>

namespace {

void DrawSessionDetails(const ImGuiSystem &ui, const EditorPlaySession &session,
                        const std::filesystem::path &initialScenePath) {
	const auto *loaded = session.GetLoadedScenePath();
	const auto &scenePath = loaded ? *loaded : initialScenePath;
	const auto sceneName = scenePath.empty() ? "Untitled Scene"
	                                        : PathUtils::ToUtf8(scenePath.filename());
	const char *status = session.IsPaused()       ? "Editor Paused"
	                     : session.IsGamePaused() ? "Game Paused"
	                                              : "Running";
	ui.Text("Scene: " + sceneName);
	if (!scenePath.empty()) {
		ImGui::SetItemTooltip("%s", PathUtils::ToUtf8(scenePath).c_str());
	}
	ui.Text(status);

	const auto data = session.GetSharedScriptData();
	if (!data.empty() && data != "{}" &&
	    ImGui::CollapsingHeader("Shared Script Data")) {
		ImGui::TextWrapped("%.*s", static_cast<int>(data.size()), data.data());
	}
}

} // namespace

void PlayStatePanel::Show() {
	open_ = true;
	focusRequested_ = true;
}

void PlayStatePanel::Reset() {
	open_ = false;
	focusRequested_ = false;
}

SceneObjectId PlayStatePanel::Draw(
    const ImGuiSystem &ui, const EditorPlaySession &session,
    const std::filesystem::path &initialScenePath) {
	if (!open_ || !session.IsPlaying()) {
		return {};
	}

	ImGui::SetNextWindowSize({400.0f, 440.0f}, ImGuiCond_FirstUseEver);

	if (focusRequested_) {
		ImGui::SetNextWindowCollapsed(false);
		focusRequested_ = false;
	}

	if (!ImGui::Begin("Play State", &open_)) {
		ImGui::End();
		return {};
	}

	DrawSessionDetails(ui, session, initialScenePath);

	SceneObjectId requested = 0;
	const auto select = [&](SceneObjectId id, const std::string &label) {
		if (ui.Selectable(label.c_str(), false)) {
			requested = id;
		}
	};

	const auto characterId = session.GetInputCharacterObjectId();
	if (const auto *character = session.GetScene().FindObject(characterId)) {
		ui.Separator();
		select(characterId, std::format("Character: {} (ID {})",
		    character->name.empty() ? "Object" : character->name, characterId));
	}

	ui.Separator();
	const auto cameraId = session.GetCameraObjectId();
	const auto *camera = session.GetScene().FindObject(cameraId);

	if (camera && camera->camera) {
		select(cameraId, std::format("Camera: {} (ID {})",
		                    camera->name.empty() ? "Object" : camera->name,
		                    cameraId));
	} else {
		ui.Text("Camera: Fixed View");
	}

	ImGui::End();
	return requested;
}
