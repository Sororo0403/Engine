#include "dialogs/AssetImportDialog.h"
#include "assets/AssetDatabase.h"
#include "assets/AudioImporter.h"
#include "assets/ModelImporter.h"
#include "assets/TextureImporter.h"
#include "graphics/ui/ImGuiSystem.h"
#include "platform/windows/PathUtils.h"
#include <exception>
#include <imgui.h>

void AssetImportDialog::Show(const AssetDatabase &assets,
                             const std::filesystem::path &folder, AssetImportKind kind) {
	kind_ = kind;
	sourceRoot_.clear();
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

AssetImportResult AssetImportDialog::Draw(const ImGuiSystem &ui, ModelManager &models) {
	const bool model = kind_ == AssetImportKind::MODEL;
	const bool audio = kind_ == AssetImportKind::AUDIO;
	const char *title = model ? "Import Model###AssetImportDialog"
	                  : audio ? "Import Audio###AssetImportDialog"
	                          : "Import Texture###AssetImportDialog";

	if (opening_) {
		ui.OpenPopup(title);
		opening_ = false;
	}

	ImGui::SetNextWindowSize({model ? 660.0f : 600.0f, 0}, ImGuiCond_Appearing);

	if (!ui.BeginPopupModal(title)) {
		return AssetImportResult::NONE;
	}

	ui.BeginDisabled(selecting_);

	if (ui.Button(model ? "Choose Model" : audio ? "Choose WAV" : "Choose Image")) {
		picker_.ShowImportSource(source_, model ? FileDialogFilter::MODEL
		                                  : audio ? FileDialogFilter::AUDIO
		                                          : FileDialogFilter::IMAGE);
		selecting_ = true;
	}

	ui.Text(PathUtils::ToUtf8(source_));
	if (model && !source_.empty()) {
		const auto sourceLabel = PathUtils::ToUtf8(sourceRoot_);
		if (ImGui::BeginCombo("Source Folder", sourceLabel.c_str())) {
			auto folder = source_.parent_path();
			while (!folder.empty()) {
				const auto label = PathUtils::ToUtf8(folder);
				if (ui.Selectable(label.c_str(), folder == sourceRoot_)) {
					sourceRoot_ = folder;
					error_.clear();
				}
				auto parent = folder.parent_path();
				if (parent == folder) {
					break;
				}
				folder = std::move(parent);
			}
			ImGui::EndCombo();
		}
	}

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

	ui.InputText(model ? "Model Folder Name" : audio ? "Audio Name" : "Image Name", name_);
	ui.EndDisabled();

	if (!error_.empty()) {
		ImGui::TextWrapped("%s", error_.c_str());
	}

	AssetImportResult result = AssetImportResult::NONE;
	ui.BeginDisabled(selecting_ || source_.empty());

	if (ui.Button("Import")) {
		try {
			const auto fileName = PathUtils::FromUtf8(name_);
			const bool imported = model
			    ? ModelImporter::Import({source_, sourceRoot_, assetRoot_, folder_, fileName},
			                            models, imported_, error_)
			    : audio
			    ? AudioImporter::Import({source_, assetRoot_, folder_, fileName}, imported_, error_)
			    : TextureImporter::Import({source_, assetRoot_, folder_, fileName}, imported_, error_);
			if (imported) {
				result = AssetImportResult::ACCEPTED;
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
		result = AssetImportResult::CANCELLED;
	}

	ui.EndDisabled();

	if (selecting_) {
		const auto selected = picker_.Draw(ui);

		if (selected == FileDialogResult::ACCEPTED) {
			const auto &source = picker_.GetSelectedPath();
			if (source_ != source) {
				source_ = source;
				if (model) {
					sourceRoot_ = source.parent_path();
					name_ = PathUtils::IsValidFileName(source.stem())
					            ? PathUtils::ToUtf8(source.stem()) : "Model";
				} else {
					name_ = PathUtils::ToUtf8(source.filename());
				}
			}
			error_.clear();
		}

		if (selected != FileDialogResult::NONE) {
			selecting_ = false;
		}
	}

	if (result != AssetImportResult::NONE) {
		ui.CloseCurrentPopup();
	}

	ui.EndPopup();
	return result;
}

const std::filesystem::path &AssetImportDialog::GetImportedPath() const {
	return imported_;
}
