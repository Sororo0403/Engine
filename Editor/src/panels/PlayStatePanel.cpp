#include "panels/PlayStatePanel.h"

#include "gameplay/EditorPlaySession.h"
#include "graphics/ui/ImGuiSystem.h"
#include "platform/windows/PathUtils.h"
#include <format>
#include <imgui.h>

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
	if (!open_) {
		return {};
	}

	ImGui::SetNextWindowSize({400.0f, 440.0f}, ImGuiCond_FirstUseEver);

	if (focusRequested_) {
		ImGui::SetNextWindowCollapsed(false);
		ImGui::SetNextWindowFocus();
		focusRequested_ = false;
	}

	if (!ImGui::Begin("Play State", &open_)) {
		ImGui::End();
		return {};
	}

	if (!session.IsPlaying()) {
		ui.Text("Stopped");
		ImGui::End();
		return {};
	}

	const auto *loaded = session.GetLoadedScenePath();
	const auto &scenePath = loaded ? *loaded : initialScenePath;
	const auto sceneName = scenePath.empty() ? "Untitled Scene"
	                                        : PathUtils::ToUtf8(scenePath.filename());
	const char *status = session.IsPaused()       ? "Editor Paused"
	                     : session.IsGamePaused() ? "Game Paused"
	                                              : "Running";
	const auto time =
	    std::format("Simulated Time: {:.3f} s", session.GetElapsedSeconds());
	ui.Text("Scene: " + sceneName);
	if (!scenePath.empty()) {
		ImGui::SetItemTooltip("%s", PathUtils::ToUtf8(scenePath).c_str());
	}
	ui.Text(status);
	ui.Text(time);

	auto data = session.GetSharedScriptData();
	if (data.empty())
		data = "{}";
	if (ImGui::CollapsingHeader("Shared Script Data")) {
		ImGui::TextWrapped("%.*s", static_cast<int>(data.size()), data.data());
	}

	SceneObjectId requested = 0;
	const auto select = [&](SceneObjectId id, const std::string &label) {
		if (ui.Selectable(label.c_str(), false)) {
			requested = id;
		}
	};

	const auto vector = [&ui](const char *label,
	                          const DirectX::XMFLOAT3 &value) {
		ui.Text(std::format("{}: {:.3f}, {:.3f}, {:.3f}", label, value.x,
		                    value.y, value.z));
	};

	ui.Separator();

	if (const auto character = session.GetCharacterState()) {
		const auto *object = session.GetScene().FindObject(character->objectId);
		const auto label = std::format("Character: {} (ID {})",
		    object && !object->name.empty() ? object->name : "Object",
		    character->objectId);
		if (object)
			select(character->objectId, label);
		else
			ui.Text(label);
		vector("Position", character->position);
		ui.Text(std::format("Vertical Velocity: {:.3f}",
		                    character->verticalVelocity));
		ui.Text(character->grounded ? "Grounded: Yes" : "Grounded: No");
		ui.Text(std::format("Respawns: {}", character->respawnCount));

		const auto *ground =
		    session.GetScene().FindObject(character->groundObjectId);
		const bool hasGround = ground && ground->collider;

		if (hasGround) {
			select(character->groundObjectId, std::format("Ground Collider: {} (ID {})",
			                    ground->name.empty() ? "Object" : ground->name,
			                    character->groundObjectId));
		} else {
			ui.Text("Ground Collider: None");
		}

	} else {
		ui.Text("Character: None");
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

	const auto &pose = session.GetCameraPose();
	vector("Position", pose.position);
	vector("Target", pose.target);

	ImGui::End();
	return requested;
}
