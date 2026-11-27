#include "dialogs/MediaImportDialog.h"
#include "assets/AssetDatabase.h"
#include "assets/AudioImporter.h"
#include "assets/TextureImporter.h"
#include "graphics/ui/ImGuiSystem.h"
#include "platform/windows/PathUtils.h"
#include <exception>
#include <imgui.h>

void MediaImportDialog::Show(const AssetDatabase &assets,
                             const std::filesystem::path &folder, bool audio) {
	audio_ = audio;
	source_.clear();
	assetRoot_ = assets.GetRootDirectory();
	folder_ = folder;
	folders_ = {{}};

	for (const auto &directory : assets.GetDirectories()) {
		folders_.push_back(directory.lexically_relative(assetRoot_));
	}

	imported_.clear();
	name_.clear();
	error_.clear();
	opening_ = true;
	selecting_ = false;
}

MediaImportResult MediaImportDialog::Draw(const ImGuiSystem &ui) {
	const char *title = audio_ ? "Import Audio###MediaImportDialog"
	                           : "Import Texture###MediaImportDialog";

	if (opening_) {
		ui.OpenPopup(title);
		opening_ = false;
	}

	ImGui::SetNextWindowSize({600, 0}, ImGuiCond_Appearing);

	if (!ui.BeginPopupModal(title)) {
		return MediaImportResult::NONE;
	}

	ui.BeginDisabled(selecting_);

	if (ui.Button(audio_ ? "Choose WAV" : "Choose Image")) {
		picker_.ShowImportSource(source_, audio_ ? FileDialogFilter::AUDIO : FileDialogFilter::IMAGE);
		selecting_ = true;
	}

	ui.Text(PathUtils::ToUtf8(source_));
	const auto preview = folder_.empty()
	                         ? std::string("Root")
	                         : PathUtils::ToUtf8(folder_);
	if (ImGui::BeginCombo("Import Folder", preview.c_str())) {
		for (const auto &folder : folders_) {
			const auto label = folder.empty() ? std::string("Root")
			                                  : PathUtils::ToUtf8(folder);
			if (ui.Selectable(label.c_str(), folder == folder_)) {
				folder_ = folder;
			}
		}

		ImGui::EndCombo();
	}

	ui.InputText(audio_ ? "Audio Name" : "Image Name", name_);
	ui.EndDisabled();

	if (!error_.empty()) {
		ImGui::TextWrapped("%s", error_.c_str());
	}

	MediaImportResult result = MediaImportResult::NONE;
	ui.BeginDisabled(selecting_ || source_.empty());

	if (ui.Button("Import")) {
		try {
			const auto fileName = PathUtils::FromUtf8(name_);
			const bool imported = audio_
			    ? AudioImporter::Import({source_, assetRoot_, folder_, fileName}, imported_, error_)
			    : TextureImporter::Import({source_, assetRoot_, folder_, fileName}, imported_, error_);
			if (imported) {
				result = MediaImportResult::ACCEPTED;
			}
		} catch (const std::exception &exception) {
			error_ = exception.what();
		}
	}

	ui.EndDisabled();
	ui.SameLine();
	ui.BeginDisabled(selecting_);

	if (ui.Button("Cancel") ||
	    (!selecting_ && ImGui::IsKeyPressed(ImGuiKey_Escape, false))) {
		result = MediaImportResult::CANCELLED;
	}

	ui.EndDisabled();

	if (selecting_) {
		const auto selected = picker_.Draw(ui);

		if (selected == FileDialogResult::ACCEPTED) {
			const auto &source = picker_.GetSelectedPath();
			if (source_ != source) {
				source_ = source;
				name_ = PathUtils::ToUtf8(source.filename());
			}
			error_.clear();
		}

		if (selected != FileDialogResult::NONE) {
			selecting_ = false;
		}
	}

	if (result != MediaImportResult::NONE) {
		ui.CloseCurrentPopup();
	}

	ui.EndPopup();
	return result;
}

const std::filesystem::path &MediaImportDialog::GetImportedPath() const {
	return imported_;
}
