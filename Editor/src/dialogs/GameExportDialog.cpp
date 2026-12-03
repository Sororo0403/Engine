#include "dialogs/GameExportDialog.h"
#include "assets/AssetFolders.h"
#include "graphics/ui/ImGuiSystem.h"
#include "platform/windows/PathUtils.h"
#include "platform/windows/ShellUtils.h"
#include <algorithm>
#include <format>
#include <imgui.h>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace {
constexpr std::size_t kIssuesPerPage = 25;

/// <summary>
/// 出力欄の入力を読み取り、ルート以外の末尾の区切りを取り除く
/// </summary>
std::filesystem::path ReadDestination(const std::string &input) {
	auto path = PathUtils::FromPathInput(input);
	if (!path.empty() && !path.has_root_path()) {
		path = PathUtils::ResolveFromExecutable(path);
	}
	if (!path.has_filename() && path.has_relative_path()) {
		path = path.parent_path();
	}
	return path;
}

/// <summary>
/// 初期値と同じ名前の項目があれば、空いている連番の出力先を探す
/// </summary>
std::filesystem::path FindAvailableDestination(
    const std::filesystem::path &destination) {
	const auto parent = destination.parent_path();
	return parent / AssetFolders::SuggestAvailableName(
	                    parent, destination.filename().native(), L"");
}

/// <summary>
/// 候補の親から既存のフォルダを探す
/// </summary>
std::filesystem::path FindExistingParent(const std::filesystem::path &output) {
	auto parent = output.parent_path();
	std::error_code error;
	while (!parent.empty() && !std::filesystem::is_directory(parent, error)) {
		auto next = parent.parent_path();
		if (next == parent) {
			return {};
		}
		parent = std::move(next);
	}

	return parent;
}

/// <summary>
/// 検索語が問題の説明または参照先に含まれるか確認する
/// </summary>
bool MatchesIssue(const GameExportIssue &issue, std::string_view filter,
                  const std::filesystem::path &searchPath) {
	const auto matchesPath = [&](const std::filesystem::path &path) {
		return PathUtils::MatchesPathSearch(path, searchPath);
	};
	const auto matchesId = [&](SceneObjectId id) {
		return id != 0 && std::to_string(id).find(filter) != std::string::npos;
	};
	return issue.message.find(filter) != std::string::npos ||
	       matchesId(issue.objectId) || matchesId(issue.transitionObjectId) ||
	       matchesPath(issue.scenePath) || matchesPath(issue.scriptPath) ||
	       matchesPath(issue.assetPath) || matchesPath(issue.transitionScenePath) ||
	       matchesPath(issue.locationPath);
}

} // namespace

bool GameExportDialog::Show(GameExportOptions options, bool includesUnsavedEdits,
                            const std::filesystem::path &projectRoot) {
	const bool resume = std::exchange(resumeDraft_, false) &&
	                    projectRoot_ == projectRoot &&
	                    options_.startupScenePath == options.startupScenePath;
	const bool recheck = resume && (HasCheckResult() || recheckRestoredDraft_);
	if (resume) {
		options.destination = options_.destination;
		options.config.title = title_;
		options.config.width = width_;
		options.config.height = height_;
	}
	projectRoot_ = projectRoot;
	options_ = std::move(options);
	defaultOutputName_ = options_.destination.filename();
	if (!PathUtils::IsValidFileName(defaultOutputName_)) {
		defaultOutputName_ = L"Game";
	}
	UpdateStartupScene(options_.startupScenePath, includesUnsavedEdits);
	if (!recheck) {
		ClearCheckResult();
	}
	error_.clear();
	browsing_ = false;
	focusField_ = GameExportField::NONE;

	if (!resume) {
		issueFilter_.clear();
		output_ = PathUtils::ToUtf8(options_.destination);
		title_ = options_.config.title;
		width_ = options_.config.width;
		height_ = options_.config.height;
		try {
			output_ = PathUtils::ToUtf8(FindAvailableDestination(options_.destination));
		} catch (const std::exception &e) {
			error_ = e.what();
		}
	}

	opening_ = true;
	return recheck;
}

void GameExportDialog::ForgetUntitledDraft() {
	if (options_.startupScenePath.empty()) {
		resumeDraft_ = false;
	}
}

void GameExportDialog::SwitchProject(const std::filesystem::path &projectRoot) {
	if (projectRoot_ == projectRoot) {
		return;
	}

	if (resumeDraft_ && !projectRoot_.empty() && !options_.startupScenePath.empty()) {
		projectDrafts_.insert_or_assign(
		    projectRoot_, Draft{std::move(options_.startupScenePath),
		                       std::move(options_.destination), std::move(output_),
		                       {std::move(title_), width_, height_}, std::move(checkResult_),
		                       std::move(issueFilter_), std::move(checkIssues_), selectedIssue_,
		                       recheckRestoredDraft_});
	}

	projectRoot_ = projectRoot;
	resumeDraft_ = false;
	ClearCheckResult();
	if (auto entry = projectDrafts_.extract(projectRoot_); !entry.empty()) {
		auto &draft = entry.mapped();
		options_.startupScenePath = std::move(draft.startupScene);
		options_.destination = std::move(draft.destination);
		output_ = std::move(draft.output);
		title_ = std::move(draft.window.title);
		width_ = draft.window.width;
		height_ = draft.window.height;
		checkResult_ = std::move(draft.checkResult);
		issueFilter_ = std::move(draft.issueFilter);
		checkIssues_ = std::move(draft.issues);
		matchingIssues_.reset();
		selectedIssue_ = draft.selectedIssue;
		recheckRestoredDraft_ = draft.recheck;
		resumeDraft_ = true;
	}
}

std::optional<GameExportDraft> GameExportDialog::GetDraft() const {
	if (!resumeDraft_ || projectRoot_.empty() || options_.startupScenePath.empty()) {
		return std::nullopt;
	}
	return GameExportDraft{options_.startupScenePath, output_, title_, width_, height_,
	                       HasCheckResult() || recheckRestoredDraft_};
}

bool GameExportDialog::CanResumeCheck(const std::filesystem::path &projectRoot,
                                      const std::filesystem::path &startupScene) const {
	return resumeDraft_ && projectRoot_ == projectRoot &&
	       options_.startupScenePath == startupScene &&
	       (HasCheckResult() || recheckRestoredDraft_);
}

void GameExportDialog::RestoreDraft(const GameExportDraft &draft) {
	if (resumeDraft_ || projectRoot_.empty()) {
		return;
	}

	options_.startupScenePath = draft.startupScenePath;
	try {
		options_.destination = ReadDestination(draft.output);
	} catch (const std::invalid_argument &) {
		options_.destination.clear();
	}
	output_ = draft.output;
	title_ = draft.title;
	width_ = draft.width;
	height_ = draft.height;
	recheckRestoredDraft_ = draft.recheck;
	resumeDraft_ = true;
}

void GameExportDialog::UpdateStartupScene(const std::filesystem::path &path,
                                          bool includesUnsavedEdits) {
	startupScene_ = path.empty() ? "Untitled" : PathUtils::ToUtf8(path);
	if (options_.startupScenePath != path) {
		issueFilter_.clear();
	}
	options_.startupScenePath = path;
	includesUnsavedEdits_ = includesUnsavedEdits;
	ClearCheckResult();
}

void GameExportDialog::FollowSavedScene(
    const std::filesystem::path &projectRoot,
    const std::filesystem::path &previousPath,
    const std::filesystem::path &savedPath) {
	if (resumeDraft_ && projectRoot_ == projectRoot &&
	    options_.startupScenePath == previousPath) {
		options_.startupScenePath = savedPath;
	}
}

void GameExportDialog::FollowStartupScene(
    const std::filesystem::path &projectRoot,
    const std::filesystem::path &previousPath,
    const std::filesystem::path &startupPath) {
	if (!resumeDraft_ || projectRoot_ != projectRoot ||
	    previousPath == startupPath || options_.startupScenePath != previousPath) {
		return;
	}

	options_.startupScenePath = startupPath;
	// 再検査は行うが、変更前の起動シーンの指摘や検索位置は引き継がない。
	selectedIssue_.reset();
	issueFilter_.clear();
}

void GameExportDialog::FollowMovedScene(
    const std::filesystem::path &projectRoot,
    std::span<const std::pair<std::filesystem::path, std::filesystem::path>> moves) {
	if (resumeDraft_ && projectRoot_ == projectRoot) {
		options_.startupScenePath = PathUtils::AfterMove(options_.startupScenePath, moves);
		matchingIssues_.reset();
		for (auto &issue : checkIssues_) {
			issue.scenePath = PathUtils::AfterMove(issue.scenePath, moves);
			auto scriptPath = PathUtils::AfterMove(issue.scriptPath, moves);
			if (scriptPath.native() != issue.scriptPath.native()) {
				if (issue.scriptDiagnosticPath.empty()) {
					issue.scriptDiagnosticPath = std::move(issue.scriptPath);
				}
				issue.scriptPath = std::move(scriptPath);
			}
			issue.assetPath = PathUtils::AfterMove(issue.assetPath, moves);
			issue.transitionScenePath = PathUtils::AfterMove(issue.transitionScenePath, moves);
			if (issue.field != GameExportField::OUTPUT_FOLDER) {
				issue.locationPath = PathUtils::AfterMove(issue.locationPath, moves);
			}
		}

		const auto searchPath = PathUtils::FromPathSearch(issueFilter_);
		if (searchPath.is_absolute()) {
			auto normalized = searchPath.lexically_normal();
			if (!normalized.has_filename() && normalized.has_relative_path()) {
				normalized = normalized.parent_path();
			}
			auto relocated = PathUtils::AfterMove(normalized, moves);
			if (relocated.native() != normalized.native()) {
				issueFilter_ = PathUtils::ToUtf8(relocated.make_preferred());
			}
		}
	}
}

namespace {

bool IsSameIssue(const GameExportIssue &issue, const GameExportIssue &previous) {
	return issue.objectId == previous.objectId &&
	       issue.scenePath == previous.scenePath &&
	       issue.scriptPath == previous.scriptPath &&
	       issue.assetPath == previous.assetPath &&
	       issue.locationPath == previous.locationPath &&
	       issue.field == previous.field &&
	       issue.transitionScenePath == previous.transitionScenePath &&
	       issue.transitionObjectId == previous.transitionObjectId &&
	       issue.message == previous.message;
}

} // namespace

void GameExportDialog::SetCheckResult(std::string message,
                                      std::vector<GameExportIssue> issues,
                                      bool continueFromIssue) {
	issueToScrollTo_.reset();
	if (!issues.empty() && continueFromIssue && selectedIssue_ &&
	    *selectedIssue_ < checkIssues_.size()) {
		const auto &previous = checkIssues_[*selectedIssue_];
		const auto searchPath = issueFilter_.empty()
		    ? std::filesystem::path{} : PathUtils::FromPathSearch(issueFilter_);
		const auto sameIssue = std::ranges::find_if(issues, [&](const GameExportIssue &issue) {
			return IsSameIssue(issue, previous) &&
			       (issueFilter_.empty() || MatchesIssue(issue, issueFilter_, searchPath));
		});
		if (sameIssue != issues.end()) {
			issueToScrollTo_ = static_cast<std::size_t>(sameIssue - issues.begin());
		}
	}
	selectedIssue_ = issueToScrollTo_;
	issuePage_ = 0;
	if (!issues.empty() && !issueToScrollTo_) {
		issueToScrollTo_ = 0;
	}
	checkResult_ = issues.empty() ? std::move(message) : std::string{};
	recheckRestoredDraft_ = false;
	checkResultStale_ = false;
	checkIssues_ = std::move(issues);
	matchingIssues_.reset();
}

const GameExportIssue &GameExportDialog::GetSelectedIssue() const {
	return checkIssues_[*selectedIssue_];
}

void GameExportDialog::ClearCheckResult() {
	checkResult_.clear();
	recheckRestoredDraft_ = false;
	checkResultStale_ = false;
	checkIssues_.clear();
	matchingIssues_.reset();
	selectedIssue_.reset();
	issueToScrollTo_.reset();
	issuePage_ = 0;
}

void GameExportDialog::ShowExportFailure(std::string error,
                                         std::vector<GameExportIssue> issues) {
	SetCheckResult(std::move(error), std::move(issues));
	Reopen();
}

void GameExportDialog::Reopen(std::string error) {
	error_ = std::move(error);
	if (!issueToScrollTo_ && selectedIssue_) {
		issueToScrollTo_ = selectedIssue_;
	}
	opening_ = true;
}

void GameExportDialog::PreserveDraft() {
	resumeDraft_ = true;
}

void GameExportDialog::CompleteExport() {
	resumeDraft_ = false;
}

bool GameExportDialog::DrawStartupScene(const ImGuiSystem &ui, bool wasBrowsing, bool hasUnsavedLinkedScene) {
	ImGui::TextWrapped("Startup Scene: %s", startupScene_.c_str());
	bool chooseStartup = false;
	if (!wasBrowsing && !projectRoot_.empty()) {
		ImGui::SetItemTooltip("Right-click to change the project's startup scene.");
		if (ImGui::BeginPopupContextItem("ExportStartupSceneOptions")) {
			chooseStartup = ui.MenuItem("Choose Startup Scene...");
			ImGui::EndPopup();
		}
	}
	if (includesUnsavedEdits_) {
		ui.Text("Includes unsaved changes to the startup scene.");
	} else if (hasUnsavedLinkedScene) {
		ImGui::TextWrapped("The editing scene has unsaved changes. Save the scene before checking "
		                   "to include them.");
	}
	return chooseStartup;
}

void GameExportDialog::BrowseForOutput() {
	auto output = options_.destination;
	browseOutputName_ = defaultOutputName_;
	try {
		const auto entered = ReadDestination(output_);
		if (PathUtils::IsValidFileName(entered.filename())) {
			browseOutputName_ = entered.filename();
		}
		if (entered.is_absolute()) {
			output = entered;
		}
	} catch (const std::exception &) {
		// 入力途中のパスを読めない場合は初期の出力先から探す。
	}
	auto parent = FindExistingParent(output);
	if (parent.empty() && output != options_.destination) {
		parent = FindExistingParent(options_.destination);
	}
	if (parent.empty() && !projectRoot_.empty()) {
		std::error_code status;
		if (std::filesystem::is_directory(projectRoot_, status)) {
			parent = projectRoot_;
		}
	}
	folderDialog_.Show(FileDialogMode::SELECT_DIRECTORY, parent);
	browsing_ = true;
}

void GameExportDialog::DrawExportFields(const ImGuiSystem &ui) {
	ui.Text("Output Folder");
	const auto focusField = std::exchange(focusField_, GameExportField::NONE);
	const auto drawField = [&](GameExportField field, const auto &drawInput) {
		if (focusField == field) {
			ImGui::SetKeyboardFocusHere();
		}
		const bool changed = drawInput();
		if (focusField == field) {
			ImGui::SetScrollHereY(0.0f);
		}
		return changed;
	};
	bool changed = drawField(GameExportField::OUTPUT_FOLDER, [&] {
		return ui.InputText("##OutputFolder", output_);
	});
	ui.SameLine();
	if (ui.Button("Browse...")) {
		BrowseForOutput();
	}
	changed |= drawField(GameExportField::TITLE, [&] {
		return ui.InputText("Game Title", title_);
	});
	changed |= drawField(GameExportField::WIDTH, [&] {
		return ImGui::InputInt("Width", &width_);
	});
	changed |= drawField(GameExportField::HEIGHT, [&] {
		return ImGui::InputInt("Height", &height_);
	});
	if (changed) {
		error_.clear();
		checkResultStale_ = HasCheckResult();
	}
}

bool GameExportDialog::UpdateIssueFilter(const ImGuiSystem &ui) {
	const bool searchable = checkIssues_.size() > 1;
	if (searchable && ui.InputText("Search Issues", issueFilter_)) {
		matchingIssues_.reset();
		if (!issueFilter_.empty()) {
			selectedIssue_.reset();
		}
		issueToScrollTo_ = selectedIssue_.value_or(0);
		issuePage_ = 0;
	}
	const std::string_view filter = searchable ? std::string_view(issueFilter_)
	                                           : std::string_view{};
	if (!filter.empty()) {
		if (!matchingIssues_) {
			const auto searchPath = PathUtils::FromPathSearch(filter);
			std::vector<std::size_t> matching;
			for (std::size_t i = 0; i < checkIssues_.size(); ++i) {
				if (MatchesIssue(checkIssues_[i], filter, searchPath))
					matching.push_back(i);
			}
			matchingIssues_.emplace(std::move(matching));
		}
	}
	return !filter.empty();
}

std::size_t GameExportDialog::GetIssueIndex(std::size_t row, bool filtered) const {
	return filtered ? (*matchingIssues_)[row] : row;
}

bool GameExportDialog::DrawIssuePaging(std::size_t issueCount, bool filtered) {
	const auto lastPage = issueCount == 0 ? 0 : (issueCount - 1) / kIssuesPerPage;
	if (issueToScrollTo_) {
		auto row = *issueToScrollTo_;
		if (filtered) {
			const auto &matching = *matchingIssues_;
			const auto found = std::ranges::lower_bound(matching, row);
			row = static_cast<std::size_t>(found - matching.begin());
		}
		issuePage_ = row / kIssuesPerPage;
	}
	issuePage_ = (std::min)(issuePage_, lastPage);
	bool resetScroll = issueToScrollTo_ == 0;
	if (lastPage != 0) {
		ImU64 page = issuePage_ + 1;
		const ImU64 firstPage = 1;
		const ImU64 pageCount = lastPage + 1;
		const auto pageFormat = std::format("%llu / {}", pageCount);
		if (ImGui::SliderScalar("Page", ImGuiDataType_U64, &page, &firstPage,
		                        &pageCount, pageFormat.c_str(), ImGuiSliderFlags_AlwaysClamp)) {
			issuePage_ = static_cast<std::size_t>(page - 1);
			selectedIssue_ = GetIssueIndex(issuePage_ * kIssuesPerPage, filtered);
			issueToScrollTo_.reset();
			resetScroll = true;
		}
	}
	return resetScroll;
}

static void DrawIssueSourceMenu(const GameExportIssue &issue, bool hasObject,
                                bool hasTransition, bool hasScript, bool hasAsset,
                                bool &showTransitionSource, bool &editScript, bool &revealAsset,
                                const ImGuiSystem &ui) {
	const bool offerTransition = hasObject && hasTransition;
	const bool offerScript = (hasObject || hasTransition) && hasScript;
	if (offerTransition || offerScript || hasAsset) {
		ImGui::OpenPopupOnItemClick("ExportIssueSource");
		ImGui::SetItemTooltip("Right-click for related source actions.");
		if (ImGui::BeginPopup("ExportIssueSource")) {
			if (offerTransition)
				showTransitionSource = ui.MenuItem("Show Transition Source");
			if (offerScript)
				editScript = ui.MenuItem("Edit Script");
			if (hasAsset) {
				revealAsset = ui.MenuItem("Show in Explorer");
				ImGui::SetItemTooltip("%s", PathUtils::ToUtf8(issue.assetPath).c_str());
			}
			ImGui::EndPopup();
		}
	}
}

void GameExportDialog::ApplyIssueAction(std::size_t i, GameExportResult &result, bool openIssue,
                                       bool showTransitionSource, bool editScript, bool revealAsset) {
	const auto &issue = checkIssues_[i];
	if (openIssue || showTransitionSource || editScript) {
		selectedIssue_ = i;
		result = showTransitionSource ? GameExportResult::OPEN_TRANSITION_SOURCE
		         : editScript ? GameExportResult::EDIT_ISSUE_SCRIPT
		                      : GameExportResult::OPEN_ISSUE;
	}
	if (revealAsset) {
		selectedIssue_ = i;
		ShellUtils::RevealLocationInExplorer(issue.assetPath, error_);
	}
	if (!issue.locationPath.empty() && issue.locationPath != issue.assetPath) {
		const auto path = PathUtils::ToUtf8(issue.locationPath);
		if (issue.message.find(path) == std::string::npos) {
			ImGui::TextWrapped("Location: %s", path.c_str());
		}
	}
}

void GameExportDialog::DrawIssueRow(const ImGuiSystem &ui, std::size_t i, GameExportResult &result) {
	const auto &issue = checkIssues_[i];
	ImGui::PushID(static_cast<int>(i));
	ImGui::TextWrapped("%s", issue.message.c_str());
	if (issueToScrollTo_ == i && i != 0) {
		ImGui::SetScrollHereY(0.0f);
	}
	const bool hasObject =
	    issue.objectId != 0 || !issue.scenePath.empty();
	const bool openIssue = hasObject &&
	    ui.Button(issue.objectId == 0 ? "Open Scene" : "Show Object");
	const bool hasTransition = issue.transitionObjectId != 0 &&
	    (issue.transitionObjectId != issue.objectId ||
	     issue.transitionScenePath != issue.scenePath);
	const bool hasScript = !issue.scriptPath.empty();
	const bool hasAsset = !issue.assetPath.empty();
	bool showTransitionSource = false;
	bool editScript = false;
	bool revealAsset = false;
	if (!hasObject) {
		if (hasTransition)
			showTransitionSource = ui.Button("Show Transition Source");
		else if (hasScript)
			editScript = ui.Button("Edit Script");
	}
	DrawIssueSourceMenu(issue, hasObject, hasTransition, hasScript, hasAsset,
	                    showTransitionSource, editScript, revealAsset, ui);
	ApplyIssueAction(i, result, openIssue, showTransitionSource, editScript, revealAsset);
	ImGui::PopID();
	ImGui::Spacing();
}

GameExportResult GameExportDialog::DrawCheckResults(const ImGuiSystem &ui) {
	GameExportResult result = GameExportResult::NONE;
	if (checkResultStale_) {
		ui.Text("Run a new check to update these results.");
	}
	if (!checkIssues_.empty()) {
		const bool filtered = UpdateIssueFilter(ui);
		const auto issueCount = !filtered ? checkIssues_.size() : matchingIssues_->size();
		const bool resetScroll = DrawIssuePaging(issueCount, filtered);
		if (issueCount == 0) {
			ui.Text("No issues match the search.");
		} else if (resetScroll) {
			ImGui::SetNextWindowScroll({-1.0f, 0.0f});
		}
		const float height = 8.0f * ImGui::GetTextLineHeightWithSpacing();
		if (issueCount != 0 && ImGui::BeginChild("ExportCheckResult", {0.0f, height})) {
			const auto first = issuePage_ * kIssuesPerPage;
			const auto end = (std::min)(first + kIssuesPerPage, issueCount);
			for (auto row = first; row < end; ++row) {
				DrawIssueRow(ui, GetIssueIndex(row, filtered), result);
			}
			issueToScrollTo_.reset();
		}
		if (issueCount != 0)
			ImGui::EndChild();
	} else if (!checkResult_.empty() && !checkResultStale_) {
		if (ImGui::BeginChild("ExportCheckSummary",
		                      {0.0f, 8.0f * ImGui::GetTextLineHeightWithSpacing()})) {
			ImGui::TextWrapped("%s", checkResult_.c_str());
		}
		ImGui::EndChild();
	}
	return result;
}

void GameExportDialog::UpdateOutputBrowser(const ImGuiSystem &ui) {
	const auto folderResult = folderDialog_.Draw(ui);
	if (folderResult == FileDialogResult::CANCELLED) {
		browsing_ = false;
	} else if (folderResult == FileDialogResult::ACCEPTED) {
		const auto candidate =
		    folderDialog_.GetSelectedPath() / browseOutputName_;
		try {
			auto output = PathUtils::ToUtf8(FindAvailableDestination(candidate));
			if (output != output_) {
				checkResultStale_ = HasCheckResult();
				output_ = std::move(output);
			}
			error_.clear();
			browsing_ = false;
		} catch (const std::invalid_argument &e) {
			output_ = PathUtils::ToUtf8(candidate);
			checkResultStale_ = HasCheckResult();
			error_ = e.what();
			focusField_ = GameExportField::OUTPUT_FOLDER;
			browsing_ = false;
		} catch (const std::exception &e) {
			folderDialog_.RetrySelection(e.what());
		}
	}
}

bool GameExportDialog::IsExportDestinationOccupied(const GameExportOptions &selected) {
	if (!selected.config.HasValidWindowTitle()) {
		focusField_ = GameExportField::TITLE;
		throw std::runtime_error("Enter a valid game title.");
	}
	if (!GameConfig::IsValidWindowDimension(selected.config.width)) {
		focusField_ = GameExportField::WIDTH;
		throw std::runtime_error("Window width must be between 1 and 8192.");
	}
	if (!GameConfig::IsValidWindowDimension(selected.config.height)) {
		focusField_ = GameExportField::HEIGHT;
		throw std::runtime_error("Window height must be between 1 and 8192.");
	}

	// 出力先の検査で失敗した場合は入力欄に戻す。
	focusField_ = GameExportField::OUTPUT_FOLDER;
	if (!selected.destination.is_absolute() ||
	    !PathUtils::IsValidFileName(selected.destination.filename())) {
		throw std::runtime_error("Choose a new output folder.");
	}
	const bool outputOccupied = std::filesystem::exists(
	    std::filesystem::symlink_status(selected.destination));
	if (outputOccupied) {
		const std::string message =
		    "That output path already exists. Choose a new folder.";
		auto issues = std::move(checkIssues_);
		std::erase_if(issues, [](const auto &issue) {
			return issue.field == GameExportField::OUTPUT_FOLDER;
		});
		issues.insert(issues.begin(), {.message = message,
		                               .locationPath = selected.destination,
		                               .field = GameExportField::OUTPUT_FOLDER});
		// 再検査まで直前の素材やシーンの指摘も確認できるようにする。
		const bool wasStale = checkResultStale_;
		issueFilter_.clear();
		SetCheckResult({}, std::move(issues));
		checkResultStale_ = wasStale;
		selectedIssue_ = 0;
	} else {
		focusField_ = GameExportField::NONE;
	}
	return outputOccupied;
}

void GameExportDialog::SubmitExportActions(bool chooseStartup, bool exportRequested,
                                           bool checkRequested, bool navigatingIssue,
                                           GameExportResult &result) {
	if (result != GameExportResult::CANCELLED &&
	    (chooseStartup || exportRequested || checkRequested ||
	     navigatingIssue)) {
		error_.clear();
		try {
			auto selected = options_;
			try {
				selected.destination = ReadDestination(output_);
			} catch (const std::invalid_argument &) {
				if (!chooseStartup && !navigatingIssue) {
					focusField_ = GameExportField::OUTPUT_FOLDER;
					throw;
				}
				// 出力先の入力が無効でも、修正箇所への移動を許可する。
				selected.destination.clear();
			}
			selected.config.title = title_;
			selected.config.width = width_;
			selected.config.height = height_;

			const bool outputOccupied = exportRequested && IsExportDestinationOccupied(selected);

			if (!outputOccupied) {
				options_ = std::move(selected);
				result = chooseStartup          ? GameExportResult::CHOOSE_STARTUP_SCENE
				         : exportRequested      ? GameExportResult::ACCEPTED
				         : checkRequested        ? GameExportResult::CHECK
				                                 : result;
			}
		} catch (const std::exception &e) {
			error_ = e.what();
		}
	}
}

void GameExportDialog::FinishExportPopup(const ImGuiSystem &ui, GameExportResult result,
                                         bool navigatingIssue) {
	if (result == GameExportResult::CANCELLED ||
	    result == GameExportResult::ACCEPTED ||
	    result == GameExportResult::CHOOSE_STARTUP_SCENE ||
	    navigatingIssue) {
		resumeDraft_ = result != GameExportResult::CANCELLED;
		ui.CloseCurrentPopup();
	} else if (result == GameExportResult::CHECK) {
		// 検査が中断された場合に備えて、再開時にも検査する。
		resumeDraft_ = true;
		recheckRestoredDraft_ = true;
	}
}

GameExportResult GameExportDialog::Draw(const ImGuiSystem &ui,
                                        bool hasUnsavedLinkedScene) {
	constexpr const char *title = "Export Game###GameExportDialog";

	if (opening_) {
		ui.OpenPopup(title);
		opening_ = false;
	}

	ImGui::SetNextWindowSize({600, 0}, ImGuiCond_Appearing);

	if (!ui.BeginPopupModal(title)) {
		return GameExportResult::NONE;
	}

	const bool wasBrowsing = browsing_;
	const bool chooseStartup = DrawStartupScene(ui, wasBrowsing, hasUnsavedLinkedScene);
	ui.BeginDisabled(wasBrowsing);
	DrawExportFields(ui);

	if (!error_.empty()) {
		ImGui::TextWrapped("%s", error_.c_str());
	}
	GameExportResult result = DrawCheckResults(ui);

	const bool exportRequested = ui.Button("Export");
	ui.SameLine();
	const bool checkRequested = ui.Button("Check Export");
	const bool navigatingIssue = result == GameExportResult::OPEN_ISSUE ||
	                             result == GameExportResult::OPEN_TRANSITION_SOURCE ||
	                             result == GameExportResult::EDIT_ISSUE_SCRIPT;
	ui.SameLine();
	if (ui.Button("Cancel") ||
	    (!browsing_ && !wasBrowsing && ImGui::IsKeyPressed(ImGuiKey_Escape, false))) {
		result = GameExportResult::CANCELLED;
	}
	ImGui::SetItemDefaultFocus();
	ui.EndDisabled();

	if (browsing_ && result == GameExportResult::NONE)
		UpdateOutputBrowser(ui);

	SubmitExportActions(chooseStartup, exportRequested, checkRequested, navigatingIssue, result);

	FinishExportPopup(ui, result, navigatingIssue);

	ui.EndPopup();
	return result;
}
