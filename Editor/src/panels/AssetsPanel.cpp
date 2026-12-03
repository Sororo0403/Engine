#include "panels/AssetsPanel.h"

#include "assets/AssetDatabase.h"
#include "assets/AssetDragDrop.h"
#include "assets/AssetFolders.h"
#include "core/Logger.h"
#include "dialogs/AssetImportDialog.h"
#include "graphics/ui/ImGuiSystem.h"
#include "platform/windows/PathUtils.h"
#include "platform/windows/ShellUtils.h"
#include "platform/windows/StringConversion.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <algorithm>
#include <exception>
#include <format>
#include <imgui.h>
#include <imgui_stdlib.h>
#include <iterator>
#include <ranges>
#include <set>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <utility>

namespace {
/// <summary>
/// 貼り付けたパスの引用符と区切りを取り除き、検索に使う文字列へ変換する
/// </summary>
std::wstring NormalizeSearch(std::string_view filter) {
	auto search = StringConversion::Utf8ToWide(filter);
	if (search.size() >= 2 && search.front() == L'"' && search.back() == L'"') {
		search = search.substr(1, search.size() - 2);
	}
	std::ranges::replace(search, L'\\', L'/');
	return search;
}

/// <summary>
/// フルパス検索では末尾の区切りを除いた絶対パスを返す
/// </summary>
std::filesystem::path FullSearchPath(std::wstring_view search) {
	std::filesystem::path path(search);
	if (!path.is_absolute()) {
		return {};
	}
	path = path.lexically_normal();
	return !path.has_filename() && path.has_relative_path() ? path.parent_path()
	                                                       : path;
}

bool IsMissingAsset(const std::filesystem::path &path) {
	if (path.empty()) {
		return false;
	}
	std::error_code error;
	const auto status = std::filesystem::symlink_status(
	    PathUtils::ResolveFromExecutable(path), error);
	return status.type() == std::filesystem::file_type::not_found;
}

/// <summary>
/// フォルダとその中身が同時に選ばれた場合は、操作対象にフォルダだけを残す
/// </summary>
std::vector<std::filesystem::path> SelectedAssetRoots(
    const std::vector<std::filesystem::path> &selection) {
	const auto less = [](const auto &a, const auto &b) {
		return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_LESS_THAN;
	};
	std::set<std::filesystem::path, decltype(less)> selected(less);
	for (const auto &path : selection) {
		selected.insert(path.lexically_normal().make_preferred());
	}

	std::vector<std::filesystem::path> roots;
	roots.reserve(selection.size());
	for (const auto &path : selection) {
		auto parent = path.lexically_normal().make_preferred().parent_path();
		for (; parent.has_relative_path() && !selected.contains(parent);
		     parent = parent.parent_path()) {
		}
		if (!parent.has_relative_path()) {
			roots.push_back(path);
		}
	}
	return roots;
}
} // namespace

void AssetsPanel::ClearNavigationRequests() {
	resultPaths_.clear();
	revealPath_.clear();
	unavailableRevealPath_.clear();
	requestedDirectory_.reset();
	revealMessage_.clear();
}

void AssetsPanel::RequestReveal(const std::filesystem::path &path) {
	ClearNavigationRequests();
	revealPath_ = path;
}

void AssetsPanel::RequestSelectResults(std::vector<std::filesystem::path> paths) {
	ClearNavigationRequests();
	resultPaths_ = std::move(paths);
	focusRequested_ = true;
}

void AssetsPanel::RelocatePaths(
    std::span<const std::pair<std::filesystem::path, std::filesystem::path>> moves,
    const std::filesystem::path &root) {
	const auto relocateList = [&](auto &paths) {
		std::ranges::transform(paths, paths.begin(), [&](const auto &path) {
			return PathUtils::AfterMove(path, moves);
		});
	};
	relocateList(clipboardItems_);
	relocateList(resultPaths_);
	relocateList(selectedItems_);
	selectionAnchor_ = PathUtils::AfterMove(selectionAnchor_, moves);
	revealPath_ = PathUtils::AfterMove(revealPath_, moves);
	unavailableRevealPath_ = PathUtils::AfterMove(unavailableRevealPath_, moves);
	auto relative =
	    PathUtils::AfterMove(root / currentDirectory_, moves).lexically_relative(root);
	currentDirectory_ = relative == L"." ? std::filesystem::path{} : std::move(relative);

	const auto path = FullSearchPath(NormalizeSearch(filter_));
	if (!path.empty()) {
		const auto relocated = PathUtils::AfterMove(path, moves);
		if (relocated.native() != path.native())
			filter_ = PathUtils::ToUtf8(relocated);
	}
}

void AssetsPanel::RemoveMissingPaths() {
	std::erase_if(selectedItems_, IsMissingAsset);
	if (IsMissingAsset(selectionAnchor_)) {
		selectionAnchor_.clear();
	}
}

void AssetsPanel::ClearSelection() {
	selectedItems_.clear();
	selectionAnchor_.clear();
}

void AssetsPanel::ResetRequests() {
	sceneOpenPath_.clear();
	prefabAppendPath_.clear();
	recyclePaths_.clear();
	referencePaths_.clear();
	renamePath_.clear();
	moveRequest_ = {};
	pasteRequest_ = {};
	importRequest_.reset();
	prefabCreateRequested_ = false;
	scriptCreateRequested_ = false;
	scriptEditPath_.clear();
	clipEditPath_.clear();
	clipCreateRequested_ = false;
}

void AssetsPanel::SetAssetType(AssetType type) {
	if (type_ == type) {
		return;
	}

	type_ = type;
	ClearSelection();
	ResetRequests();
	revealMessage_.clear();
	scrollToSelected_ = false;
	scrollToTop_ = true;
}

void AssetsPanel::OpenDirectory(std::filesystem::path directory) {
	currentDirectory_.swap(directory);
	ClearSelection();
	filter_.clear();
	unavailableRevealPath_.clear();
	revealMessage_.clear();
	scrollToSelected_ = false;
	scrollToTop_ = true;
}

void AssetsPanel::RestoreDirectory(const std::filesystem::path &requested,
                                   const AssetDatabase &assets) {
	// 検索失敗中はフォルダの有無を確定できないため、次の更新まで場所を保つ。
	if (requested.empty() || !assets.GetError().empty()) {
		if (requested != currentDirectory_) {
			OpenDirectory(requested);
		}
		return;
	}

	auto folder = requested;
	const auto &root = assets.GetRootDirectory();
	const auto &directories = assets.GetDirectories();
	folder.make_preferred();
	while (!folder.empty()) {
		const auto found = std::ranges::find_if(directories, [&](const auto &directory) {
			const auto relative = directory.lexically_relative(root).make_preferred();
			if (relative == folder) {
				return true;
			}
			if (CompareStringOrdinal(relative.c_str(), -1, folder.c_str(), -1,
			                         TRUE) != CSTR_EQUAL) {
				return false;
			}
			std::error_code error;
			return std::filesystem::equivalent(
			    PathUtils::ResolveFromExecutable(directory),
			    PathUtils::ResolveFromExecutable(root / folder), error);
		});
		if (found != directories.end()) {
			folder = found->lexically_relative(root);
			break;
		}

		auto parent = folder.parent_path();
		if (parent == folder) {
			folder.clear();
			break;
		}
		folder = std::move(parent);
	}
	if (folder != currentDirectory_) {
		OpenDirectory(std::move(folder));
	}
}

bool AssetsPanel::SelectAsset(const std::filesystem::path &path,
                              const AssetDatabase &assets) {
	if (path.native().find(L'\0') != std::wstring::npos) {
		throw std::invalid_argument("Invalid asset path.");
	}

	const auto target = PathUtils::ResolveFromExecutable(path);
	const auto directory = PathUtils::GetExecutableDirectory();

	if (directory.empty()) {
		throw std::runtime_error("実行ファイルのフォルダを取得できません。");
	}

	std::error_code error;

	if (!std::filesystem::is_regular_file(target, error)) {
		return false;
	}

	const auto select = [&](const auto &paths, AssetType type, bool aliases) {
		const auto found = std::find_if(
		    paths.begin(), paths.end(), [&](const auto &candidate) {
			    if (!aliases) {
				    return (directory / candidate).lexically_normal() == target;
			    }

			    std::error_code equivalentError;
			    return std::filesystem::equivalent(directory / candidate,
			                                       target, equivalentError);
		    });

		if (found == paths.end()) {
			return false;
		}

		auto selected = *found;
		auto folder = selected.lexically_relative(assets.GetRootDirectory())
		                  .parent_path();
		SetAssetType(type);
		selectedItems_ = {selected};
		selectionAnchor_ = std::move(selected);
		currentDirectory_.swap(folder);
		filter_.clear();
		scrollToSelected_ = true;
		scrollToTop_ = false;
		return true;
	};

	// 全種類の通常パスを先に探し、別名の場合だけファイルの照合を行う。
	for (const bool aliases : {false, true}) {
		if (select(assets.GetAnimationClips(), AssetType::ANIMATION_CLIP, aliases) ||
		    select(assets.GetScripts(), AssetType::SCRIPT, aliases) ||
		    select(assets.GetModels(), AssetType::MODEL, aliases) ||
		    select(assets.GetTextures(), AssetType::TEXTURE, aliases) ||
		    select(assets.GetMaterials(), AssetType::MATERIAL, aliases) ||
		    select(assets.GetAudioClips(), AssetType::AUDIO, aliases) ||
		    select(assets.GetScenes(), AssetType::SCENE, aliases) ||
		    select(assets.GetPrefabs(), AssetType::PREFAB, aliases)) {
			return true;
		}
	}

	return false;
}

bool AssetsPanel::RefreshDrawIndex(AssetDatabase &assets, bool &refreshAttempted) {
	if (std::exchange(refreshAttempted, true))
		return false;
	refreshed_ = assets.Refresh();
	return refreshed_;
}

void AssetsPanel::RefreshDrawAssets(AssetDatabase &assets, bool &refreshAttempted) {
	if (RefreshDrawIndex(assets, refreshAttempted)) {
		auto retry = std::exchange(unavailableRevealPath_, {});
		revealMessage_.clear();
		RestoreDirectory(currentDirectory_, assets);
		RemoveMissingPaths();
		if (!retry.empty()) {
			revealPath_ = std::move(retry);
		}
	}
}

void AssetsPanel::RefreshAfterExplorer(AssetDatabase &assets, bool &refreshAttempted) {
	if (explorerFocus_ != ExplorerFocus::IDLE) {
		DWORD foregroundProcess = 0;
		GetWindowThreadProcessId(GetForegroundWindow(), &foregroundProcess);
		const auto editorProcess = GetCurrentProcessId();
		if (foregroundProcess != 0 && foregroundProcess != editorProcess) {
			explorerFocus_ = ExplorerFocus::WAITING_FOR_RETURN;
		} else if (foregroundProcess == editorProcess &&
		           explorerFocus_ == ExplorerFocus::WAITING_FOR_RETURN) {
			explorerFocus_ = ExplorerFocus::IDLE;
			RefreshDrawAssets(assets, refreshAttempted);
		}
	}
}

void AssetsPanel::ProcessRevealRequest(AssetDatabase &assets, bool &refreshAttempted) {
	if (!revealPath_.empty()) {
		try {
			bool selected = SelectAsset(revealPath_, assets);
			if (!selected && RefreshDrawIndex(assets, refreshAttempted)) {
				selected = SelectAsset(revealPath_, assets);
			}
			if (selected) {
				revealMessage_.clear();
				unavailableRevealPath_.clear();
			} else if (assets.GetError().empty()) {
				revealMessage_ = "Asset is not in the indexed Assets folder.";
			} else {
				revealMessage_ = "Could not locate the asset because Assets could not be refreshed.";
			}
		} catch (const std::exception &error) {
			Logger::Error(
			    std::format("AssetsPanel::RequestReveal: {}", error.what()));
			revealMessage_ =
			    "Could not locate the asset. See the log for details.";
		}

		if (!revealMessage_.empty()) {
			unavailableRevealPath_ = revealPath_;
		}
		revealPath_.clear();
	}
}

void AssetsPanel::SelectOperationResults(const AssetDatabase &assets) {
	if (!resultPaths_.empty() && assets.GetError().empty()) {
		std::erase_if(resultPaths_, IsMissingAsset);
		if (resultPaths_.empty()) {
			revealMessage_ = "The files from the last operation are no longer available.";
			unavailableRevealPath_.clear();
		} else {
			const auto parent = resultPaths_.front().parent_path();
			const auto directory = parent == assets.GetRootDirectory()
			                           ? std::filesystem::path{}
			                           : parent.lexically_relative(assets.GetRootDirectory());
			OpenDirectory(directory);
			// フォルダはどの種類でも表示される。ファイルがあればその種類を開く。
			for (const auto &path : resultPaths_) {
				if (path.parent_path() == parent && SelectAsset(path, assets)) {
					break;
				}
			}
			selectedItems_ = std::exchange(resultPaths_, {});
			selectionAnchor_ = selectedItems_.front();
			scrollToSelected_ = true;
		}
	}
}

void AssetsPanel::ProcessDirectoryRequest(const AssetDatabase &assets) {
	const auto &directories = assets.GetDirectories();
	if (requestedDirectory_ && assets.GetError().empty()) {
		try {
			const auto target = AssetFolders::Resolve(assets.GetRootDirectory(),
			                                          *requestedDirectory_);
			std::filesystem::path selected;

			if (!PathUtils::IsSameFile(target, assets.GetRootDirectory())) {
				const auto found = std::find_if(
				    directories.begin(), directories.end(),
				    [&](const auto &directory) {
					    return PathUtils::IsSameFile(target, directory);
				    });

				if (found == directories.end()) {
					throw std::runtime_error(
					    "Folder is not in the current Assets index.");
				}

				selected = found->lexically_relative(assets.GetRootDirectory());
			}

			OpenDirectory(std::move(selected));
		} catch (const std::exception &error) {
			Logger::Error(
			    std::format("AssetsPanel::OpenDirectory: {}", error.what()));
			revealMessage_ =
			    "Could not open the Assets folder. Right-click Explorer and choose "
			    "Refresh Assets, then try again.";
		}

		requestedDirectory_.reset();
	}
}

struct AssetsPanel::DrawFrame {
	AssetsPanel &panel;
	const ImGuiSystem &ui;
	const AssetDatabase &assets;
	const std::filesystem::path &root;
	bool canEditAssets;
	bool hasAssetRoot;
	bool canWriteAssets;
	bool canManageFiles;
	std::filesystem::path currentFolder;
	std::filesystem::path draggedPath;
	std::filesystem::path dropDirectory;
	bool refreshRequested = false;
	std::optional<std::filesystem::path> nextDirectory;
	std::wstring search;
	std::filesystem::path executableDirectory;
	bool absoluteSearch = false;
	bool searching = false;
	bool mixedTypes = false;
	using VisibleEntry = std::pair<AssetType, const std::filesystem::path *>;
	std::vector<VisibleEntry> visibleEntries;
	std::size_t visibleFolderCount = 0;
	const VisibleEntry *selectedEntry = nullptr;
	const VisibleEntry *primary = nullptr;
	const char *primaryLabel = nullptr;
	std::filesystem::path *primaryRequest = nullptr;

	struct AssetGroup {
		AssetGroup(AssetType type, const char *label,
		           const std::vector<std::filesystem::path> &paths)
		    : type(type), label(label), paths(paths) {}

		AssetType type;
		const char *label;
		const std::vector<std::filesystem::path> &paths;
	};
	const AssetGroup filesByType[8]{
	    {AssetType::MODEL, "Models", assets.GetModels()},
	    {AssetType::TEXTURE, "Textures", assets.GetTextures()},
	    {AssetType::AUDIO, "Audio", assets.GetAudioClips()},
	    {AssetType::SCENE, "Scenes", assets.GetScenes()},
	    {AssetType::PREFAB, "Prefabs", assets.GetPrefabs()},
	    {AssetType::SCRIPT, "Scripts", assets.GetScripts()},
	    {AssetType::ANIMATION_CLIP, "Animation Clips", assets.GetAnimationClips()},
	    {AssetType::MATERIAL, "Materials", assets.GetMaterials()}};

	DrawFrame(AssetsPanel &panel, const ImGuiSystem &ui, const AssetDatabase &assets,
	          bool canEditAssets)
	    : panel(panel), ui(ui), assets(assets), root(assets.GetRootDirectory()),
	      canEditAssets(canEditAssets), hasAssetRoot(!root.empty()),
	      canWriteAssets(hasAssetRoot && canEditAssets && assets.GetError().empty()),
	      canManageFiles(canWriteAssets && root.is_absolute()),
	      currentFolder(panel.currentDirectory_.empty() ? root : root / panel.currentDirectory_) {}

	auto Paths() {
		return visibleEntries | std::views::transform(
		    [](const auto &entry) -> const auto & { return *entry.second; });
	}
	auto Files() const {
		return std::span{visibleEntries}.subspan(visibleFolderCount);
	}

	void AcceptFolder(const std::filesystem::path &directory);
	void DrawExplorer();
	void DrawAddMenu(bool canCreatePrefab);
	void DrawParentFolder();
	bool DrawTypePicker();
	void DrawSearch();
	bool IsVisiblePath(const std::filesystem::path &path);
	void CollectVisibleEntries();
	bool IsSelected(const std::filesystem::path &path);
	void SyncSingleSelection();
	void PruneSelection();
	void SelectRow(const std::filesystem::path &path, bool modifiers);
	void SelectContextRow(const std::filesystem::path &path);
	void StoreClipboard(bool cut);
	void RequestPaste();
	void DrawAssetMenu(const std::filesystem::path &path);
	void DrawStatus();
	void SelectPrimaryAction(std::filesystem::path &requestedPath);
	void DrawFolderRow(const std::filesystem::path &directory);
	void DrawFileRow(AssetType assetType, const std::filesystem::path &assetPath);
	static bool IsRowDoubleClicked();
	void DrawEntries();
	bool CanHandleShortcuts();
	void HandleFileShortcuts();
	void HandleShortcuts();
	void FinishRequests();
};

void AssetsPanel::DrawFrame::AcceptFolder(const std::filesystem::path &directory) {
	if (!canManageFiles) {
		return;
	}

	auto source = AssetDragDrop::AcceptAssetTarget();

	if (!source.empty()) {
		draggedPath = std::move(source);
		dropDirectory = directory;
	}
}

void AssetsPanel::DrawFrame::DrawExplorer() {
	if (hasAssetRoot) {
		if (ui.Button("Explorer")) {
			panel.unavailableRevealPath_.clear();
			if (ShellUtils::OpenDirectory(currentFolder, panel.revealMessage_))
				panel.explorerFocus_ = ExplorerFocus::WAITING_FOR_LEAVE;
		}
		if (ImGui::BeginItemTooltip()) {
			ImGui::TextUnformatted("Open in Explorer\nRight-click to refresh Assets.");
			ImGui::TextUnformatted(PathUtils::ToUtf8(currentFolder).c_str());
			ImGui::EndTooltip();
		}
		if (ImGui::BeginPopupContextItem("AssetExplorerActions")) {
			refreshRequested = ui.MenuItem("Refresh Assets");
			ImGui::EndPopup();
		}
	}
}

void AssetsPanel::DrawFrame::DrawAddMenu(bool canCreatePrefab) {
	if (canWriteAssets) {
		ui.SameLine();
		if (ui.Button("Add Asset"))
			ImGui::OpenPopup("AddAsset");
	}
	if (ImGui::BeginPopup("AddAsset")) {
		if (canWriteAssets) {
			if (ui.MenuItem("Import Texture..."))
				panel.importRequest_ = AssetImportKind::TEXTURE;
			if (ui.MenuItem("Import Model..."))
				panel.importRequest_ = AssetImportKind::MODEL;
			if (ui.MenuItem("Import Audio..."))
				panel.importRequest_ = AssetImportKind::AUDIO;

			ui.Separator();
			if (canCreatePrefab && ui.MenuItem("Create Prefab from Selection"))
				panel.prefabCreateRequested_ = true;
			if (ui.MenuItem("Create Script"))
				panel.scriptCreateRequested_ = true;
			if (ui.MenuItem("Create Animation Clip"))
				panel.clipCreateRequested_ = true;
		} else {
			ImGui::CloseCurrentPopup();
		}
		ImGui::EndPopup();
	}
}

void AssetsPanel::DrawFrame::DrawParentFolder() {
	if (!panel.currentDirectory_.empty()) {
		if (ImGui::GetContentRegionAvail().x >= 340.f)
			ui.SameLine();
		if (ui.Button("Up"))
			nextDirectory = panel.currentDirectory_.parent_path();
		ui.SameLine();
		const auto folder = PathUtils::ToUtf8(panel.currentDirectory_.filename());
		ImGui::TextUnformatted(folder.c_str());
	}
}

bool AssetsPanel::DrawFrame::DrawTypePicker() {
	bool scopeChanged = false;
	const bool searchingAllTypes = !panel.filter_.empty() && panel.searchAllTypes_;
	const auto activeGroup = std::ranges::find(filesByType, panel.type_, &AssetGroup::type);
	const auto typePreview = searchingAllTypes ? "All Asset Types"
	    : activeGroup == std::end(filesByType) ? "" : activeGroup->label;
	ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * .42f);
	if (ImGui::BeginCombo("##AssetType", typePreview)) {
		if (!panel.filter_.empty() && ui.Selectable("All Asset Types", searchingAllTypes) &&
		    !searchingAllTypes) {
			panel.searchAllTypes_ = true;
			scopeChanged = true;
		}
		for (const auto &group : filesByType) {
			if (ui.Selectable(group.label, !searchingAllTypes && panel.type_ == group.type)) {
				panel.SetAssetType(group.type);
				if (searchingAllTypes) {
					panel.searchAllTypes_ = false;
					scopeChanged = true;
				}
			}
		}

		ImGui::EndCombo();
	}
	ui.SameLine();
	return scopeChanged;
}

void AssetsPanel::DrawFrame::DrawSearch() {
	search = NormalizeSearch(panel.filter_);
	auto searchPath = FullSearchPath(search);
	if (hasAssetRoot) {
		bool scopeChanged = false;
		if (searchPath.empty()) {
			scopeChanged = DrawTypePicker();
		}
		ImGui::SetNextItemWidth(-1.f);
		const bool searchChanged = ImGui::InputTextWithHint("##AssetSearch", "Search", &panel.filter_);
		ImGui::SetItemTooltip("Search by name, or paste a full path to search all asset types.");
		if (searchChanged) {
			search = NormalizeSearch(panel.filter_);
			searchPath = FullSearchPath(search);
		}

		if (searchChanged || scopeChanged) {
			panel.unavailableRevealPath_.clear();
			panel.scrollToTop_ = true;
			// 検索で隠れたアセットを誤って操作しないよう選択を解除する
			panel.ClearSelection();
			panel.scrollToSelected_ = false;
			panel.revealMessage_.clear();
		}
	}
	absoluteSearch = !searchPath.empty();
	if (absoluteSearch) {
		search = searchPath.generic_wstring();
	}

	searching = !panel.filter_.empty();
	mixedTypes = absoluteSearch || (searching && panel.searchAllTypes_);
}

bool AssetsPanel::DrawFrame::IsVisiblePath(const std::filesystem::path &path) {
	if (absoluteSearch) {
		std::filesystem::path absolute;
		if (path.is_relative()) {
			if (executableDirectory.empty()) {
				executableDirectory = PathUtils::ResolveFromExecutable(L".");
			}
			absolute = executableDirectory / path;
		} else {
			absolute = path;
		}
		const auto text = absolute.lexically_normal().generic_wstring();
		return CompareStringOrdinal(text.c_str(), -1, search.c_str(), -1,
		                            TRUE) == CSTR_EQUAL;
	}
	const auto relative = path.lexically_relative(root);
	if (!searching) {
		return relative.parent_path() == panel.currentDirectory_;
	}
	const auto text = relative.generic_wstring();
	return !search.empty() &&
	       FindStringOrdinal(FIND_FROMSTART, text.data(),
	                         static_cast<int>(text.size()), search.c_str(),
	                         static_cast<int>(search.size()), TRUE) >= 0;
}

void AssetsPanel::DrawFrame::CollectVisibleEntries() {
	for (const auto &directory : assets.GetDirectories()) {
		if (IsVisiblePath(directory)) {
			visibleEntries.emplace_back(AssetType::FOLDER, &directory);
		}
	}

	visibleFolderCount = visibleEntries.size();
	for (const auto &group : filesByType) {
		if (!mixedTypes && group.type != panel.type_) {
			continue;
		}
		for (const auto &path : group.paths) {
			if (IsVisiblePath(path)) {
				visibleEntries.emplace_back(group.type, &path);
			}
		}
	}
}

bool AssetsPanel::DrawFrame::IsSelected(const std::filesystem::path &path) {
	return std::ranges::find(panel.selectedItems_, path) != panel.selectedItems_.end();
}

void AssetsPanel::DrawFrame::SyncSingleSelection() {
	const auto visibleFiles = Files();
	selectedEntry = nullptr;
	if (panel.selectedItems_.size() == 1) {
		const auto found = std::ranges::find(
		    visibleFiles, panel.selectedItems_.front(),
		    [](const auto &entry) -> const auto & { return *entry.second; });
		if (found != visibleFiles.end()) {
			selectedEntry = &*found;
		}
	}
}

void AssetsPanel::DrawFrame::PruneSelection() {
	auto visible = Paths();
	std::erase_if(panel.selectedItems_, [&](const auto &path) {
		return std::ranges::find(visible, path) == visible.end();
	});
	if (std::ranges::find(visible, panel.selectionAnchor_) == visible.end()) {
		panel.selectionAnchor_ = panel.selectedItems_.empty() ? std::filesystem::path{}
		                                         : panel.selectedItems_.back();
	}
	SyncSingleSelection();
}

void AssetsPanel::DrawFrame::SelectRow(const std::filesystem::path &path, bool modifiers) {
	auto visible = Paths();
	const auto &io = ImGui::GetIO();
	auto anchor = std::ranges::find(visible, panel.selectionAnchor_);

	auto last = std::ranges::find(visible, path);

	if (modifiers && io.KeyShift && anchor != visible.end() &&
	    last != visible.end()) {
		if (last < anchor) {
			std::swap(anchor, last);
		}
		panel.selectedItems_.assign(anchor, std::next(last));
	} else {
		if (modifiers && io.KeyCtrl) {
			if (!std::erase(panel.selectedItems_, path)) {
				panel.selectedItems_.push_back(path);
			}
		} else {
			panel.selectedItems_ = {path};
		}
		panel.selectionAnchor_ = path;
	}

	SyncSingleSelection();
	panel.scrollToSelected_ = false;
	panel.revealMessage_.clear();
}

void AssetsPanel::DrawFrame::SelectContextRow(const std::filesystem::path &path) {
	if (!IsSelected(path)) {
		SelectRow(path, false);
	}
}

void AssetsPanel::DrawFrame::StoreClipboard(bool cut) {
	panel.clipboardItems_ = SelectedAssetRoots(panel.selectedItems_);
	panel.clipboardRoot_ = root;
	panel.clipboardCut_ = cut;
}

void AssetsPanel::DrawFrame::RequestPaste() {
	if (std::ranges::any_of(panel.clipboardItems_, IsMissingAsset)) {
		panel.unavailableRevealPath_.clear();
		panel.revealMessage_ = "Some copied or cut items are missing. "
		                 "Restore them or copy or cut a new selection.";
	} else {
		panel.pasteRequest_ = {panel.clipboardItems_, currentFolder};
	}
}

void AssetsPanel::DrawFrame::DrawAssetMenu(const std::filesystem::path &path) {
	if (ui.MenuItem("Show in Explorer")) {
		panel.unavailableRevealPath_.clear();
		if (ShellUtils::RevealInExplorer(path, panel.revealMessage_))
			panel.explorerFocus_ = ExplorerFocus::WAITING_FOR_LEAVE;
	}
	if (canManageFiles && !panel.selectedItems_.empty()) {
		ImGui::Separator();
		if (ui.MenuItem("Copy", "Ctrl+C"))
			StoreClipboard(false);
		if (panel.selectedItems_.size() == 1 && ui.MenuItem("Rename...", "F2"))
			panel.renamePath_ = path;
		if (ui.MenuItem("Move to Recycle Bin...", "Delete"))
			panel.recyclePaths_ = SelectedAssetRoots(panel.selectedItems_);
	}
	if (canEditAssets && root.is_absolute() && ui.MenuItem("Find References..."))
		panel.referencePaths_ = panel.selectedItems_;
}

void AssetsPanel::DrawFrame::DrawStatus() {
	if (!hasAssetRoot) {
		ImGui::TextWrapped("Choose an Assets folder before importing or organizing assets.");
	} else if (!assets.GetError().empty()) {
		ImGui::TextWrapped("Refresh failed. Showing the last successful listing.");
		ImGui::SetItemTooltip("%s", assets.GetError().c_str());
	}

	if (!panel.revealMessage_.empty()) {
		ImGui::TextWrapped("%s", panel.revealMessage_.c_str());
		if (!panel.unavailableRevealPath_.empty() && ImGui::BeginItemTooltip()) {
			ImGui::TextUnformatted(PathUtils::ToUtf8(panel.unavailableRevealPath_).c_str());
			ImGui::EndTooltip();
		}
	}
}

void AssetsPanel::DrawFrame::SelectPrimaryAction(std::filesystem::path &requestedPath) {
	// 対象がある時だけ一覧の下に主操作を出す。
	primary = selectedEntry;
	if (canEditAssets && primary) {
		switch (primary->first) {
		case AssetType::MODEL:
			primaryLabel = "Add to Scene";
			primaryRequest = &requestedPath;
			break;
		case AssetType::SCENE:
			primaryLabel = "Open Scene";
			primaryRequest = &panel.sceneOpenPath_;
			break;
		case AssetType::PREFAB:
			primaryLabel = "Add Prefab";
			primaryRequest = &panel.prefabAppendPath_;
			break;
		default:
			break;
		}
	}
}

void AssetsPanel::DrawFrame::DrawFolderRow(const std::filesystem::path &directory) {
	const auto name = !searching
	                      ? directory.filename()
	                      : directory.lexically_relative(root);
	const auto label = std::format(
	    "[Folder] {}", PathUtils::ToUtf8(name));
	ImGui::PushID(PathUtils::ToUtf8(directory).c_str());

	if (ui.Selectable(label.c_str(), IsSelected(directory))) {
		SelectRow(directory, true);
	}
	if (panel.scrollToSelected_ && panel.selectionAnchor_ == directory) {
		ImGui::SetScrollHereY(0.5f);
		panel.scrollToSelected_ = false;
	}
	if (IsRowDoubleClicked()) {
		SelectRow(directory, false);
		nextDirectory = searching ? name : directory.lexically_relative(root);
	}

	AcceptFolder(directory);

	if (canManageFiles) {
		if (AssetDragDrop::DrawSource(directory, AssetDragDrop::Kind::FOLDER)) {
			SelectContextRow(directory);
		}
	}

	if (ImGui::BeginPopupContextItem()) {
		SelectContextRow(directory);
		DrawAssetMenu(directory);
		ImGui::EndPopup();
	}

	ImGui::PopID();
}

void AssetsPanel::DrawFrame::DrawFileRow(AssetType assetType, const std::filesystem::path &assetPath) {
	ImGui::PushID(PathUtils::ToUtf8(assetPath).c_str());
	const auto label = PathUtils::ToUtf8(
	    !searching ? assetPath.filename()
	                    : assetPath.lexically_relative(root));

	const bool selected =
	    ui.Selectable(label.c_str(), IsSelected(assetPath));
	auto *openRequest = assetType == AssetType::SCRIPT ? &panel.scriptEditPath_
	                  : assetType == AssetType::ANIMATION_CLIP ? &panel.clipEditPath_
	                  : assetType == AssetType::SCENE ? &panel.sceneOpenPath_
	                                                 : nullptr;
	// 通常の選択確定はボタンを離した時。ダブルクリックの押下は別に受け取る。
	const bool doubleClicked = canEditAssets && openRequest &&
	    IsRowDoubleClicked();
	if (selected || doubleClicked) {
		SelectRow(assetPath, !doubleClicked);
	}
	if (doubleClicked) {
		*openRequest = assetPath;
	}

	if (ImGui::BeginPopupContextItem()) {
		SelectContextRow(assetPath);
		DrawAssetMenu(assetPath);

		ImGui::EndPopup();
	}

	if (panel.scrollToSelected_ && panel.selectionAnchor_ == assetPath) {
		ImGui::SetScrollHereY(0.5f);
		panel.scrollToSelected_ = false;
	}

	if (AssetDragDrop::DrawSource(assetPath, assetType)) {
		SelectContextRow(assetPath);
	}

	ui.PopID();
}

bool AssetsPanel::DrawFrame::IsRowDoubleClicked() {
	return ImGui::IsItemHovered() &&
	       ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
	       !ImGui::GetIO().KeyCtrl && !ImGui::GetIO().KeyShift;
}

void AssetsPanel::DrawFrame::DrawEntries() {
	const bool drawEntries = ui.BeginChild(
	    "AssetEntries", 0.0f, primaryRequest ? -ImGui::GetFrameHeightWithSpacing() : 0.0f);

	if (drawEntries) {
		if (panel.scrollToTop_) {
			ImGui::SetScrollY(0.0f);
			panel.scrollToTop_ = false;
		}

		for (const auto &directory : Paths() | std::views::take(visibleFolderCount)) {
			DrawFolderRow(directory);
		}
		for (const auto &[assetType, path] : Files()) {
			DrawFileRow(assetType, *path);
		}

		if (hasAssetRoot && visibleEntries.empty()) {
			ui.Text(!searching ? "No folders or assets."
			                        : "No matching assets.");
		}

		if (canManageFiles && !panel.clipboardItems_.empty() &&
		    ImGui::BeginPopupContextWindow("AssetsBackground",
		                                   ImGuiPopupFlags_MouseButtonRight |
		                                       ImGuiPopupFlags_NoOpenOverItems)) {
			if (ui.MenuItem("Paste", "Ctrl+V")) {
				RequestPaste();
			}
			ImGui::EndPopup();
		}
	}

	ui.EndChild();
}

bool AssetsPanel::DrawFrame::CanHandleShortcuts() {
	const auto &io = ImGui::GetIO();
	return !nextDirectory &&
	    ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows |
	                           ImGuiFocusedFlags_NoPopupHierarchy) &&
	    !io.AppFocusLost && !ui.IsTextInputActive() && !ImGui::IsAnyItemActive() &&
	    !ImGui::GetDragDropPayload() &&
	    !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId |
	                                     ImGuiPopupFlags_AnyPopupLevel) &&
	    !io.KeyShift && !io.KeyAlt && !io.KeySuper;
}

void AssetsPanel::DrawFrame::HandleFileShortcuts() {
	const auto &io = ImGui::GetIO();
	if (io.KeyCtrl) {
		const bool copy = ImGui::IsKeyPressed(ImGuiKey_C, false);
		const bool cut = ImGui::IsKeyPressed(ImGuiKey_X, false);

		if (!panel.selectedItems_.empty() && (copy || cut)) {
			StoreClipboard(cut);
		}

		if (!panel.clipboardItems_.empty() && ImGui::IsKeyPressed(ImGuiKey_V, false)) {
			RequestPaste();
		}
	} else if (panel.selectedItems_.size() == 1 &&
	           ImGui::IsKeyPressed(ImGuiKey_F2, false)) {
		panel.renamePath_ = panel.selectedItems_.front();
	} else if (!panel.selectedItems_.empty() &&
	           ImGui::IsKeyPressed(ImGuiKey_Delete, false)) {
		panel.recyclePaths_ = SelectedAssetRoots(panel.selectedItems_);
	}
}

void AssetsPanel::DrawFrame::HandleShortcuts() {
	if (!CanHandleShortcuts()) {
		return;
	}
	const auto &io = ImGui::GetIO();
	auto visible = Paths();
	if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_A, false)) {
		panel.selectedItems_.assign(visible.begin(), visible.end());
		panel.selectionAnchor_ = visible.empty() ? std::filesystem::path{} : visible.front();
		SyncSingleSelection();
	} else if (!io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
		panel.ClearSelection();
		panel.scrollToSelected_ = false;
		SyncSingleSelection();
	} else if (canManageFiles) {
		HandleFileShortcuts();
	}
}

void AssetsPanel::DrawFrame::FinishRequests() {
	auto visible = Paths();
	if (primaryRequest && selectedEntry == primary && ui.Button(primaryLabel)) {
		*primaryRequest = *primary->second;
	}

	if (!draggedPath.empty() && std::ranges::find(visible, draggedPath) != visible.end()) {
		panel.moveRequest_.sources = IsSelected(draggedPath)
		                           ? SelectedAssetRoots(panel.selectedItems_)
		                           : std::vector<std::filesystem::path>{std::move(draggedPath)};
		panel.moveRequest_.directory = std::move(dropDirectory);
	}
}

std::filesystem::path
AssetsPanel::Draw(const ImGuiSystem &ui, AssetDatabase &assets,
                  bool canEditAssets, bool canCreatePrefab) {
	refreshed_ = false;
	ResetRequests();

	const bool focusWindow = focusRequested_ || !revealPath_.empty() ||
	                         (requestedDirectory_ && assets.GetError().empty());

	if (focusWindow) {
		ImGui::SetNextWindowCollapsed(false);
		ImGui::SetNextWindowFocus();
	}

	const bool windowVisible = ui.BeginWindow("Assets");

	if (focusWindow) {
		ui.FocusWindow("Assets");
	}

	if (!windowVisible) {
		ui.EndWindow();
		return {};
	}
	focusRequested_ = false;

	bool refreshAttempted = false;
	RefreshAfterExplorer(assets, refreshAttempted);
	ProcessRevealRequest(assets, refreshAttempted);
	SelectOperationResults(assets);
	ProcessDirectoryRequest(assets);
	RestoreDirectory(currentDirectory_, assets);

	DrawFrame frame(*this, ui, assets, canEditAssets);
	frame.DrawExplorer();
	frame.DrawAddMenu(canCreatePrefab);
	frame.DrawParentFolder();
	frame.DrawSearch();
	frame.CollectVisibleEntries();
	frame.PruneSelection();

	if (!clipboardItems_.empty() && clipboardRoot_ != frame.root) {
		clipboardItems_.clear();
		clipboardCut_ = false;
	}

	std::filesystem::path requestedPath;
	frame.DrawStatus();
	frame.SelectPrimaryAction(requestedPath);
	frame.DrawEntries();
	if (frame.nextDirectory) {
		OpenDirectory(std::move(*frame.nextDirectory));
	}
	frame.HandleShortcuts();
	frame.FinishRequests();
	if (frame.refreshRequested) {
		RefreshDrawAssets(assets, refreshAttempted);
	}
	ui.EndWindow();
	return requestedPath;
}

void AssetsPanel::Clear() {
	ResetRequests();
	explorerFocus_ = ExplorerFocus::IDLE;
	clipboardItems_.clear();
	clipboardRoot_.clear();
	clipboardCut_ = false;
	requestedDirectory_.reset();
	type_ = AssetType::MODEL;
	ClearSelection();
	currentDirectory_.clear();
	filter_.clear();
	revealPath_.clear();
	resultPaths_.clear();
	unavailableRevealPath_.clear();
	focusRequested_ = false;
	revealMessage_.clear();
	scrollToSelected_ = false;
	scrollToTop_ = true;
}

const std::vector<std::filesystem::path> &AssetsPanel::GetRecycleRequest() const {
	return recyclePaths_;
}

const std::vector<std::filesystem::path> &AssetsPanel::GetReferenceRequest() const {
	return referencePaths_;
}

const std::filesystem::path &AssetsPanel::GetRenameRequest() const {
	return renamePath_;
}

const AssetsPanel::MoveRequest &AssetsPanel::GetMoveRequest() const {
	return moveRequest_;
}

const AssetsPanel::MoveRequest &AssetsPanel::GetPasteRequest() const {
	return pasteRequest_;
}

bool AssetsPanel::IsCutPaste() const {
	return clipboardCut_;
}

void AssetsPanel::FinishPaste() {
	if (clipboardCut_) {
		clipboardItems_.clear();
		clipboardCut_ = false;
	}
}

const std::filesystem::path &AssetsPanel::GetOpenDirectory() const {
	return currentDirectory_;
}

void AssetsPanel::RequestOpenDirectory(const std::filesystem::path &folder) {
	ClearNavigationRequests();
	requestedDirectory_ = folder;
}

const std::filesystem::path &AssetsPanel::GetSceneOpenRequest() const {
	return sceneOpenPath_;
}

const std::filesystem::path &AssetsPanel::GetPrefabAppendRequest() const {
	return prefabAppendPath_;
}

bool AssetsPanel::IsPrefabCreateRequested() const {
	return prefabCreateRequested_;
}
