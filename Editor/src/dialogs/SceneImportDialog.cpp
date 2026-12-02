#include "dialogs/SceneImportDialog.h"
#include "assets/AssetDatabase.h"
#include "graphics/ui/ImGuiSystem.h"
#include "platform/windows/PathUtils.h"
#include <exception>
#include <imgui.h>

void SceneImportDialog::Show(const AssetDatabase &assets,
                             const std::filesystem::path &folder) {
	options_ = {};
	options_.assetRoot = assets.GetRootDirectory();
	options_.folder = folder;

	created_.clear();
	name_ = "Imported Scene";
	error_.clear();
	opening_ = true;
	selecting_ = false;
}

SceneImportResult SceneImportDialog::Draw(const ImGuiSystem &ui, Scene &scene) {
	constexpr const char *title = "Import Game Scene###SceneImportDialog";

	if (opening_) {
		ui.OpenPopup(title);
		opening_ = false;
	}

	ImGui::SetNextWindowSize({660, 0}, ImGuiCond_Appearing);

	if (!ui.BeginPopupModal(title)) {
		return SceneImportResult::NONE;
	}

	DrawSourceControls(ui);

	if (!error_.empty()) {
		ImGui::TextWrapped("%s", error_.c_str());
	}

	SceneImportResult result = SceneImportResult::NONE;
	if (!options_.source.empty()) {
		ui.BeginDisabled(selecting_);

		if (ui.Button("Import") && ImportScene(scene)) {
			result = SceneImportResult::ACCEPTED;
		}

		ui.EndDisabled();

		ui.SameLine();
	}
	ui.BeginDisabled(selecting_);

	if (result == SceneImportResult::NONE &&
	    (ui.Button("Cancel") ||
	     (!selecting_ && ImGui::IsKeyPressed(ImGuiKey_Escape, false)))) {
		result = SceneImportResult::CANCELLED;
	}

	ui.EndDisabled();

	UpdateSourcePicker(ui);

	if (result != SceneImportResult::NONE) {
		ui.CloseCurrentPopup();
	}

	ui.EndPopup();
	return result;
}

void SceneImportDialog::DrawSourceControls(const ImGuiSystem &ui) {
	ui.BeginDisabled(selecting_);

	if (ui.Button("Choose Game Configuration")) {
		picker_.ShowImportSource(options_.source, FileDialogFilter::GAME_CONFIG);
		selecting_ = true;
	}

	if (!options_.source.empty()) {
		ui.SameLine();
		ImGui::TextWrapped("%s", PathUtils::ToUtf8(options_.source).c_str());
	}
	const auto destination = options_.folder.empty() ? std::string("Assets root")
	                                                 : PathUtils::ToUtf8(options_.folder);
	ImGui::TextWrapped("Import Folder: %s", destination.c_str());

	if (!options_.source.empty())
		ui.InputText("Scene Folder Name", name_);
	ui.EndDisabled();
}

bool SceneImportDialog::ImportScene(Scene &scene) {
	try {
		options_.folderName = PathUtils::FromUtf8(name_);
		return SceneImporter::Import(options_, scene, created_, error_);
	} catch (const std::exception &exception) {
		error_ = exception.what();
		return false;
	}
}

void SceneImportDialog::UpdateSourcePicker(const ImGuiSystem &ui) {
	if (selecting_) {
		const auto selected = picker_.Draw(ui);

		if (selected == FileDialogResult::ACCEPTED) {
			options_.source = picker_.GetSelectedPath();
			error_.clear();
		}

		if (selected != FileDialogResult::NONE) {
			selecting_ = false;
		}
	}
}

const std::filesystem::path &SceneImportDialog::GetCreatedDirectory() const {
	return created_;
}
