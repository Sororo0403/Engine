#include "dialogs/FileDialog.h"

#include "graphics/ui/ImGuiSystem.h"
#include "platform/windows/PathUtils.h"

#include <Windows.h>
#include <exception>
#include <format>
#include <imgui.h>
#include <imgui_stdlib.h>
#include <memory>
#include <shobjidl.h>
#include <stdexcept>
#include <system_error>
#include <utility>
#include <wrl/client.h>

namespace {
void CheckDialogResult(HRESULT result) {
	if (FAILED(result)) {
		throw std::runtime_error(std::format(
		    "Windows file dialog failed (HRESULT 0x{:08X}).",
		    static_cast<unsigned long>(result)));
	}
}

bool IsSaveMode(FileDialogMode mode) {
	return mode == FileDialogMode::SAVE || mode == FileDialogMode::SAVE_NEW;
}
bool MatchesFileFilter(const std::filesystem::path &path, FileDialogFilter filter) {
	switch (filter) {
	case FileDialogFilter::MODEL:
		return PathUtils::IsModelFile(path);
	case FileDialogFilter::IMAGE:
		return PathUtils::IsImageFile(path);
	case FileDialogFilter::AUDIO:
		return PathUtils::HasExtension(path, ".wav");
	case FileDialogFilter::FONT:
		return PathUtils::IsFontFile(path);
	default:
		return PathUtils::HasExtension(path, ".json");
	}
}

std::filesystem::path RequireExistingDirectory(const std::filesystem::path &directory) {

	if (!directory.is_absolute() ||
	    directory.native().find(L'\0') != std::wstring::npos) {
		throw std::invalid_argument("Enter an absolute folder path.");
	}

	const auto resolved = std::filesystem::canonical(directory);

	if (!std::filesystem::is_directory(resolved)) {
		throw std::invalid_argument("Choose an existing folder.");
	}

	return resolved;
}

void ValidateModeForFilter(FileDialogMode mode, FileDialogFilter filter) {
	if (((filter == FileDialogFilter::IMAGE ||
	      filter == FileDialogFilter::MODEL ||
	      filter == FileDialogFilter::AUDIO ||
	      filter == FileDialogFilter::FONT) &&
	     mode != FileDialogMode::OPEN) ||
	    (filter == FileDialogFilter::GAME_CONFIG &&
	     mode == FileDialogMode::SELECT_DIRECTORY) ||
	    ((filter == FileDialogFilter::PROJECT || filter == FileDialogFilter::GAME_EXPORT) &&
	     mode != FileDialogMode::SELECT_DIRECTORY)) {
		throw std::invalid_argument(
		    "This file type does not support the requested operation.");
	}
}

bool IsJsonFileSelection(FileDialogMode mode, FileDialogFilter filter) {
	return mode != FileDialogMode::SELECT_DIRECTORY &&
	       (filter == FileDialogFilter::SCENE || filter == FileDialogFilter::GAME_CONFIG);
}

void ConfigureWindowsDialog(IFileDialog &dialog, bool pickFolder, bool save,
                            const char *title, FileDialogFilter filter,
                            const std::string &fileName) {
	FILEOPENDIALOGOPTIONS options{};
	CheckDialogResult(dialog.GetOptions(&options));
	options |= FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR;
	if (pickFolder) {
		options |= FOS_PICKFOLDERS;
	} else if (save) {
		// 保存名の補完後に、Editor 側で既存ファイルと上書き可否を確認する。
		options &= ~FOS_OVERWRITEPROMPT;
	} else {
		options |= FOS_FILEMUSTEXIST;
	}
	CheckDialogResult(dialog.SetOptions(options));
	const std::string_view caption(title);
	CheckDialogResult(dialog.SetTitle(
	    PathUtils::FromUtf8(std::string(caption.substr(0, caption.find("###")))).c_str()));

	if (!pickFolder) {
		const COMDLG_FILTERSPEC type =
		    filter == FileDialogFilter::MODEL ? COMDLG_FILTERSPEC{L"3D models", L"*.glb;*.gltf;*.obj"}
		    : filter == FileDialogFilter::IMAGE ? COMDLG_FILTERSPEC{L"Images", L"*.png;*.jpg;*.jpeg;*.bmp;*.tif;*.tiff;*.gif"}
		    : filter == FileDialogFilter::AUDIO ? COMDLG_FILTERSPEC{L"WAV audio", L"*.wav"}
		    : filter == FileDialogFilter::FONT ? COMDLG_FILTERSPEC{L"Fonts", L"*.ttf;*.otf"}
		                                         : COMDLG_FILTERSPEC{L"JSON files", L"*.json"};
		CheckDialogResult(dialog.SetFileTypes(1, &type));
		if (!fileName.empty()) {
			const auto name = PathUtils::FromPathInput(fileName).filename();
			CheckDialogResult(dialog.SetFileName(name.c_str()));
		}
	}
}

const char *GetSelectionButtonLabel(FileDialogMode mode, FileDialogFilter filter) {
	if (filter == FileDialogFilter::PROJECT)
		return "Open Project";
	if (filter == FileDialogFilter::GAME_EXPORT)
		return "Open Game Export";
	if (mode == FileDialogMode::SELECT_DIRECTORY)
		return "Select Folder";
	return mode == FileDialogMode::OPEN ? "Open" : "Save";
}

} // namespace

void FileDialog::Show(FileDialogMode mode,
                      const std::filesystem::path &initialPath,
                      FileDialogFilter filter, std::string title) {
	ValidateModeForFilter(mode, filter);

	filter_ = filter;
	title_ = std::move(title);
	mode_ = mode;
	selectedPath_.clear();
	failedProject_.clear();
	offerPreviousProjectSession_ = false;
	restorePreviousProjectSession_ = false;
	error_.clear();
	fileName_.clear();
	directoryText_.clear();
	destinationExists_ = false;
	overwriteConfirmed_ = false;
	openRequest_ = OpenRequest::WINDOWS;

	try {
		directory_ = PathUtils::GetExecutableDirectory();

		if (!initialPath.empty()) {
			const auto resolved = PathUtils::ResolveFromExecutable(initialPath);

			std::error_code error;

			if (mode_ == FileDialogMode::SELECT_DIRECTORY ||
			    std::filesystem::is_directory(resolved, error)) {
				directory_ = resolved;
			} else {
				directory_ = resolved.parent_path();
				fileName_ = PathUtils::ToUtf8(resolved.filename());
			}
		}

		if (IsSaveMode(mode_) && fileName_.empty()) {
			fileName_ = filter_ == FileDialogFilter::GAME_CONFIG
			                ? "Game.settings.json"
			                : "Untitled.scene.json";
		}

		directoryText_ = PathUtils::ToUtf8(directory_);
	} catch (const std::exception &error) {
		error_ = error.what();
	}
}

void FileDialog::ShowImportSource(const std::filesystem::path &source,
                                 FileDialogFilter filter) {
	if (!source.empty()) {
		Show(FileDialogMode::OPEN, source, filter);
		return;
	}

	auto folder = selectedPath_.empty() ? directory_ : selectedPath_.parent_path();
	std::error_code status;
	if (!folder.empty() && !std::filesystem::is_directory(folder, status)) {
		folder.clear();
	}
	Show(FileDialogMode::OPEN, folder, filter);
}

void FileDialog::RetrySelection(std::string error,
                                std::filesystem::path failedLocation) {
	const bool selectingFolder = mode_ == FileDialogMode::SELECT_DIRECTORY;
	const auto folder = selectingFolder ? selectedPath_ : selectedPath_.parent_path();
	error_.clear();
	if (!folder.empty() && folder != directory_)
		ChangeDirectory(folder);
	if (!selectingFolder && !selectedPath_.empty()) {
		fileName_ = PathUtils::ToUtf8(selectedPath_.filename());
	}
	selectedPath_.clear();
	if (!error.empty()) {
		error_ = std::move(error);
	}
	failedProject_ = std::move(failedLocation);
	destinationExists_ = false;
	overwriteConfirmed_ = false;
	openRequest_ = OpenRequest::EDITOR;
}

FileDialogResult FileDialog::BrowseWindows(const char *title) {
	using Microsoft::WRL::ComPtr;
	const bool pickFolder = mode_ == FileDialogMode::SELECT_DIRECTORY;
	const bool save = IsSaveMode(mode_);
	constexpr DWORD restoreSessionControl = 100;

	try {
		ComPtr<IFileDialog> dialog;
		CheckDialogResult(CoCreateInstance(save ? __uuidof(FileSaveDialog) : __uuidof(FileOpenDialog),
		                                   nullptr, CLSCTX_INPROC_SERVER,
		                                   IID_PPV_ARGS(dialog.GetAddressOf())));
		ConfigureWindowsDialog(*dialog.Get(), pickFolder, save, title, filter_, fileName_);

		auto initialFolder = ReadFolderInput();
		std::error_code folderError;
		if (!initialFolder.is_absolute() ||
		    initialFolder.native().find(L'\0') != std::wstring::npos ||
		    !std::filesystem::is_directory(initialFolder, folderError)) {
			initialFolder = directory_;
		}

		ComPtr<IShellItem> folder;
		if (!initialFolder.empty() && SUCCEEDED(SHCreateItemFromParsingName(
		        initialFolder.c_str(), nullptr, IID_PPV_ARGS(folder.GetAddressOf())))) {
			CheckDialogResult(dialog->SetFolder(folder.Get()));
		}

		ComPtr<IFileDialogCustomize> controls;
		if (offerPreviousProjectSession_) {
			CheckDialogResult(dialog.As(&controls));
			CheckDialogResult(controls->AddCheckButton(
			    restoreSessionControl, L"Restore the previous scene and Assets folder",
			    restorePreviousProjectSession_));
		}

		const auto shown = dialog->Show(GetActiveWindow());
		if (shown == HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
			return FileDialogResult::CANCELLED;
		}
		CheckDialogResult(shown);
		if (offerPreviousProjectSession_) {
			BOOL restore = FALSE;
			CheckDialogResult(controls->GetCheckButtonState(restoreSessionControl, &restore));
			restorePreviousProjectSession_ = restore != FALSE;
		}

		ComPtr<IShellItem> item;
		CheckDialogResult(dialog->GetResult(item.GetAddressOf()));
		PWSTR rawPath = nullptr;
		CheckDialogResult(item->GetDisplayName(SIGDN_FILESYSPATH, &rawPath));
		const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> path(rawPath, CoTaskMemFree);
		const std::filesystem::path selected(path.get());
		directory_ = pickFolder ? selected : selected.parent_path();
		directoryText_ = PathUtils::ToUtf8(directory_);
		if (!pickFolder) {
			fileName_ = PathUtils::ToUtf8(selected.filename());
		}
		return AcceptSelection() ? FileDialogResult::ACCEPTED : FileDialogResult::NONE;
	} catch (const std::exception &error) {
		error_ = error.what();
		return FileDialogResult::NONE;
	}
}

const char *FileDialog::GetDialogTitle() const {
	return
	    !title_.empty() ? title_.c_str()
	    : mode_ == FileDialogMode::SELECT_DIRECTORY ? "Select Folder###FileDialog"
	    : filter_ == FileDialogFilter::GAME_CONFIG
	        ? (mode_ == FileDialogMode::OPEN
	               ? "Open Game Configuration###FileDialog"
	               : "Save Game Configuration###FileDialog")
	    : filter_ == FileDialogFilter::MODEL ? "Open Model###FileDialog"
	    : filter_ == FileDialogFilter::IMAGE ? "Open Image###FileDialog"
	    : filter_ == FileDialogFilter::AUDIO ? "Open Audio###FileDialog"
	    : filter_ == FileDialogFilter::FONT ? "Open Font###FileDialog"
	    : mode_ == FileDialogMode::OPEN      ? "Open Scene###FileDialog"
	                                         : "Save Scene###FileDialog";
}

FileDialogResult FileDialog::DrawOverwriteConfirmation(const ImGuiSystem &ui) {
	FileDialogResult result = FileDialogResult::NONE;
	ui.Text("This file already exists:");
	ui.Text(PathUtils::ToUtf8(selectedPath_));
	ui.Text("Overwrite it?");
	ui.Separator();

	if (ui.Button("Overwrite")) {
		overwriteConfirmed_ = true;
		result = FileDialogResult::ACCEPTED;
	}
	ui.SameLine();

	if (ui.Button("Back")) {
		destinationExists_ = false;
	}
	if (!error_.empty()) {
		ImGui::TextWrapped("%s", error_.c_str());
	}
	return result;
}

bool FileDialog::DrawFileNameInput() {
	bool fileSubmitted = false;

	if (mode_ != FileDialogMode::SELECT_DIRECTORY) {
		const bool enterSubmits = mode_ != FileDialogMode::SAVE;
		const bool submittedByEnter = ImGui::InputText(
		    "File name", &fileName_, enterSubmits ? ImGuiInputTextFlags_EnterReturnsTrue
		                                         : ImGuiInputTextFlags_None);
		fileSubmitted = enterSubmits && submittedByEnter;
		if (ImGui::IsItemEdited()) {
			error_.clear();
		}
		ImGui::SetItemTooltip(enterSubmits
		                          ? "Enter a file name or paste the full file path, then press Enter."
		                          : "Enter a file name or paste the full save path.");
	}
	return fileSubmitted;
}

void FileDialog::DrawSelectionFeedback(const ImGuiSystem &ui) {
	if (!error_.empty()) {
		ImGui::TextWrapped("%s", error_.c_str());
	}

	if (!failedProject_.empty()) {
		const auto failedPath = PathUtils::ToUtf8(failedProject_);
		if (failedPath != directoryText_ && failedPath != fileName_ &&
		    error_.find(failedPath) == std::string::npos) {
			ImGui::TextWrapped("Path: %s", failedPath.c_str());
		}
	}

	if (filter_ == FileDialogFilter::PROJECT && offerPreviousProjectSession_) {
		ui.Checkbox("Restore the previous scene and Assets folder",
		            restorePreviousProjectSession_);
	}
}

bool FileDialog::DrawSelectionForm(const ImGuiSystem &ui, const char *title,
                                   FileDialogResult &result) {
	const bool selectingFolder = mode_ == FileDialogMode::SELECT_DIRECTORY;
	const bool folderSubmitted = ImGui::InputText(
	    "Folder", &directoryText_,
	    selectingFolder ? ImGuiInputTextFlags_EnterReturnsTrue : ImGuiInputTextFlags_None);
	if (filter_ == FileDialogFilter::PROJECT) {
		ImGui::SetItemTooltip("Paste the project folder or the full path to project.json.");
	} else if (filter_ == FileDialogFilter::GAME_EXPORT) {
		ImGui::SetItemTooltip("Paste the export folder or the full path to Game.exe or game.json.");
	} else if (mode_ != FileDialogMode::SELECT_DIRECTORY) {
		ImGui::SetItemTooltip("Enter the folder containing the file.");
	}

	if (ui.Button("Browse in Windows...")) {
		const auto windowsResult = BrowseWindows(title);
		if (windowsResult == FileDialogResult::ACCEPTED) {
			result = windowsResult;
			return true;
		}
	}
	const bool fileSubmitted = DrawFileNameInput();

	DrawSelectionFeedback(ui);

	ui.Separator();

	const bool submitted = ui.Button(GetSelectionButtonLabel(mode_, filter_));
	if ((submitted || fileSubmitted || (selectingFolder && folderSubmitted)) &&
	    AcceptSelection()) {
		result = FileDialogResult::ACCEPTED;
	}
	return false;
}

FileDialogResult FileDialog::Draw(const ImGuiSystem &ui) {
	const char *title = GetDialogTitle();

	const auto openRequest = std::exchange(openRequest_, OpenRequest::NONE);
	if (openRequest != OpenRequest::NONE) {
		if (openRequest == OpenRequest::WINDOWS) {
			const auto result = BrowseWindows(title);
			if (result != FileDialogResult::NONE) {
				return result;
			}
		}
		ui.OpenPopup(title);
	}

	if (!ui.BeginPopupModal(title)) {
		return FileDialogResult::NONE;
	}

	FileDialogResult result = FileDialogResult::NONE;

	if (destinationExists_) {
		result = DrawOverwriteConfirmation(ui);
	} else if (DrawSelectionForm(ui, title, result)) {
		// Windows already accepted the selection, so close the fallback popup.
		ui.CloseCurrentPopup();
		ui.EndPopup();
		return result;
	}

	ui.SameLine();

	if (ui.Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
		result = FileDialogResult::CANCELLED;
	}

	if (result != FileDialogResult::NONE) {
		ui.CloseCurrentPopup();
	}

	ui.EndPopup();
	return result;
}

const std::filesystem::path &FileDialog::GetSelectedPath() const {
	return selectedPath_;
}

std::string_view FileDialog::GameExportOpenProblem(const std::filesystem::path &directory) {
	if (directory.empty())
		return "Choose a game export folder.";

	std::error_code error;
	const auto folder = std::filesystem::status(directory, error);
	if (folder.type() == std::filesystem::file_type::not_found)
		return "The export folder was not found.";
	if (error)
		return "Could not access the export folder.";
	if (!std::filesystem::is_directory(folder))
		return "The export path is not a folder.";

	const bool hasGame = std::filesystem::is_regular_file(directory / L"Game.exe", error);
	const bool hasConfig = std::filesystem::is_regular_file(directory / L"game.json", error);
	if (!hasGame && !hasConfig)
		return "Game.exe and game.json are missing or are not regular files.";
	if (!hasGame)
		return "Game.exe is missing or is not a regular file.";
	if (!hasConfig)
		return "game.json is missing or is not a regular file.";
	return {};
}

void FileDialog::ChangeDirectory(const std::filesystem::path &path) {
	try {
		if (!path.is_absolute()) {
			error_ = "Enter an absolute folder path.";
			return;
		}

		std::error_code error;

		if (!std::filesystem::is_directory(path, error)) {
			error_ = error ? error.message() : "The folder does not exist.";
			return;
		}

		auto next = path.lexically_normal();
		auto text = PathUtils::ToUtf8(next);

		directory_.swap(next);
		directoryText_.swap(text);

		error_.clear();
	} catch (const std::exception &error) {
		error_ = error.what();
	}
}

std::filesystem::path FileDialog::ReadFilePath(const std::filesystem::path &input) const {
	const bool absoluteInput = input.is_absolute();
	auto name = absoluteInput ? input.filename() : input;

	if (!PathUtils::IsValidFileName(name)) {
		throw std::invalid_argument("Enter a valid file name.");
	}

	if (IsSaveMode(mode_) && !name.has_extension()) {
		name += filter_ == FileDialogFilter::GAME_CONFIG ? ".json" : ".scene.json";
		if (!PathUtils::IsValidFileName(name)) {
			throw std::invalid_argument("The complete file name is too long or invalid.");
		}
	}

	if (!MatchesFileFilter(name, filter_)) {
		throw std::invalid_argument(
		    filter_ == FileDialogFilter::MODEL   ? "Choose a GLB, glTF or OBJ model."
		    : filter_ == FileDialogFilter::IMAGE ? "Choose a PNG, JPEG, BMP, TIFF or GIF image."
		    : filter_ == FileDialogFilter::AUDIO ? "Choose a WAV audio file."
		    : filter_ == FileDialogFilter::FONT ? "Choose a TTF or OTF font file."
		                                         : "Use a .json file name.");
	}

	// ファイル名だけの場合は、Folder欄の場所を基準にする。
	const auto folder = absoluteInput ? input.parent_path() : ReadFolderInput();
	if (!folder.is_absolute() || folder.native().find(L'\0') != std::wstring::npos) {
		throw std::invalid_argument("Enter an absolute folder path.");
	}
	return folder / name;
}

void FileDialog::HandleExistingSaveDestination(
    const std::filesystem::path &input) {
	if (input.is_absolute()) {
		ChangeDirectory(selectedPath_.parent_path());
		fileName_ = PathUtils::ToUtf8(selectedPath_.filename());
	}
	if (mode_ == FileDialogMode::SAVE) {
		destinationExists_ = true;
	} else {
		error_ = "Choose a new filename. This file already exists:\n" +
		         PathUtils::ToUtf8(selectedPath_);
	}
}

bool FileDialog::AcceptSelection() {
	overwriteConfirmed_ = false;
	const bool choosingJson = IsJsonFileSelection(mode_, filter_);
	if (choosingJson) {
		failedProject_.clear();
	}
	try {
		error_.clear();

		if (mode_ == FileDialogMode::SELECT_DIRECTORY) {
			auto selected = RequireExistingDirectory(ReadFolderInput());
			selectedPath_.swap(selected);
			return true;
		}

		const auto input = PathUtils::FromPathInput(fileName_);
		const auto path = ReadFilePath(input);
		if (choosingJson) {
			// 親フォルダが消えている場合も、入力されたパスをエラー画面で確認できるようにする。
			failedProject_ = path;
		}
		const auto folder = RequireExistingDirectory(path.parent_path());
		auto candidate = folder / path.filename();

		std::error_code error;
		const auto status = std::filesystem::status(candidate, error);
		if (error && !std::filesystem::status_known(status)) {
			error_ = error.message();
			return false;
		}

		const bool exists = std::filesystem::exists(status);
		if (mode_ == FileDialogMode::OPEN && !exists) {
			error_ = "The file does not exist.";
			return false;
		}

		if (exists && !std::filesystem::is_regular_file(status)) {
			error_ = "The selected path is not a file.";
			return false;
		}

		selectedPath_.swap(candidate);
		if (choosingJson) {
			failedProject_.clear();
		}

		if (IsSaveMode(mode_) && exists) {
			HandleExistingSaveDestination(input);
			return false;
		}

		return true;
	} catch (const std::exception &error) {
		error_ = error.what();
		return false;
	}
}

std::filesystem::path FileDialog::ReadFolderInput() const {
	auto path = PathUtils::FromPathInput(directoryText_);
	const auto filename = path.filename();
	const auto named = [&](const wchar_t *expected) {
		return CompareStringOrdinal(filename.c_str(), -1, expected, -1, TRUE) ==
		       CSTR_EQUAL;
	};
	const bool isManifest = filter_ == FileDialogFilter::PROJECT && named(L"project.json");
	const bool isExportFile = filter_ == FileDialogFilter::GAME_EXPORT &&
	                          (named(L"Game.exe") || named(L"game.json"));
	std::error_code error;
	if (path.is_absolute() && (isManifest || isExportFile) &&
	    std::filesystem::is_regular_file(path, error)) {
		path = path.parent_path();
	}
	return path;
}
