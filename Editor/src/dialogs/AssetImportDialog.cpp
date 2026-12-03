#include "dialogs/AssetImportDialog.h"
#include "assets/AssetDatabase.h"
#include "assets/AudioImporter.h"
#include "assets/ModelImporter.h"
#include "assets/TextureImporter.h"
#include "graphics/ui/ImGuiSystem.h"
#include "platform/windows/PathUtils.h"
#include <exception>
#include <imgui.h>

namespace {
struct ImportLabels {
	const char *title = "Import Texture###AssetImportDialog";
	const char *chooseButton = "Choose Image";
	const char *nameField = "Image Name";
	FileDialogFilter filter = FileDialogFilter::IMAGE;
};

ImportLabels GetImportLabels(AssetImportKind kind) {
	switch (kind) {
	case AssetImportKind::MODEL:
		return {"Import Model###AssetImportDialog", "Choose Model",
		        "Model Folder Name", FileDialogFilter::MODEL};
	case AssetImportKind::AUDIO:
		return {"Import Audio###AssetImportDialog", "Choose WAV",
		        "Audio Name", FileDialogFilter::AUDIO};
	default:
		return {};
	}
}
} // namespace

void AssetImportDialog::Show(const AssetDatabase &assets,
                             const std::filesystem::path &folder, AssetImportKind kind) {
	kind_ = kind;
	sourceRoot_.clear();
	source_.clear();
	assetRoot_ = assets.GetRootDirectory();
	folder_ = folder;

	imported_.clear();
	name_.clear();
	error_.clear();
	opening_ = true;
	selecting_ = false;
}

AssetImportResult AssetImportDialog::Draw(const ImGuiSystem &ui, ModelManager &models) {
	const bool model = kind_ == AssetImportKind::MODEL;
	const auto labels = GetImportLabels(kind_);

	if (opening_) {
		ui.OpenPopup(labels.title);
		opening_ = false;
	}

	ImGui::SetNextWindowSize({model ? 660.0f : 600.0f, 0}, ImGuiCond_Appearing);

	if (!ui.BeginPopupModal(labels.title)) {
		return AssetImportResult::NONE;
	}

	ui.BeginDisabled(selecting_);

	if (ui.Button(labels.chooseButton)) {
		picker_.ShowImportSource(source_, labels.filter);
		selecting_ = true;
	}

	if (!source_.empty()) {
		ui.SameLine();
		ImGui::TextWrapped("%s", PathUtils::ToUtf8(source_.filename()).c_str());
		if (ImGui::BeginItemTooltip()) {
			ImGui::TextUnformatted(PathUtils::ToUtf8(source_).c_str());
			ImGui::EndTooltip();
		}
	}
	if (model && !source_.empty()) {
		DrawSourceFolder(ui);
	}

	const auto destination = folder_.empty() ? std::string("Assets root")
	                                         : PathUtils::ToUtf8(folder_);
	ImGui::TextWrapped("Import Folder: %s", destination.c_str());

	if (!source_.empty())
		ui.InputText(labels.nameField, name_);
	ui.EndDisabled();

	if (!error_.empty()) {
		ImGui::TextWrapped("%s", error_.c_str());
	}

	const auto result = DrawActions(ui, models);

	UpdateSourcePicker(ui);

	if (result != AssetImportResult::NONE) {
		ui.CloseCurrentPopup();
	}

	ui.EndPopup();
	return result;
}

void AssetImportDialog::DrawSourceFolder(const ImGuiSystem &ui) {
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

AssetImportResult AssetImportDialog::DrawActions(const ImGuiSystem &ui,
                                                ModelManager &models) {
	const bool model = kind_ == AssetImportKind::MODEL;
	const bool audio = kind_ == AssetImportKind::AUDIO;

	AssetImportResult result = AssetImportResult::NONE;
	if (!source_.empty()) {
		ui.BeginDisabled(selecting_);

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
	}
	ui.BeginDisabled(selecting_);

	if (ui.Button("Cancel") ||
	    (!selecting_ && ImGui::IsKeyPressed(ImGuiKey_Escape, false))) {
		result = AssetImportResult::CANCELLED;
	}

	ui.EndDisabled();
	return result;
}

void AssetImportDialog::UpdateSourcePicker(const ImGuiSystem &ui) {
	if (selecting_) {
		const auto selected = picker_.Draw(ui);

		if (selected == FileDialogResult::ACCEPTED) {
			const auto &source = picker_.GetSelectedPath();
			if (source_ != source) {
				source_ = source;
				if (kind_ == AssetImportKind::MODEL) {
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
}

const std::filesystem::path &AssetImportDialog::GetImportedPath() const {
	return imported_;
}
