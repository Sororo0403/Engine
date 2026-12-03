#include "panels/ConsolePanel.h"

#include "core/Logger.h"
#include "graphics/ui/ImGuiSystem.h"
#include "platform/windows/PathUtils.h"
#include "scripting/LuaScript.h"

#include <algorithm>
#include <format>
#include <imgui.h>
#include <utility>

namespace {
/// <summary>
/// ログの重要度を表示名へ変換する
/// </summary>
/// <param name="level">重要度</param>
/// <returns>表示用の固定文字列</returns>
const char *LevelName(LogLevel level) {
	switch (level) {
	case LogLevel::LOG_INFO:
		return "Info";
	case LogLevel::LOG_WARNING:
		return "Warning";
	case LogLevel::LOG_ERROR:
		return "Error";
	}

	return "Unknown";
}
} // namespace

void ConsolePanel::Show() {
	open_ = true;
	focusRequested_ = true;
	scrollRequested_ = true;
}

void ConsolePanel::ShowPlayError(std::uint64_t logId) {
	Show();
	requestedPlayErrorId_ = logId;
}

void ConsolePanel::MarkPlayStart() {
	playStartBoundary_ = Logger::BeginPlayLog();
	requestedPlayErrorId_ = 0;
	if (latestPlayOnly_) {
		selectedId_ = 0;
		scrollRequested_ = true;
	}
}

bool ConsolePanel::MatchesFilter(const LogEntry &entry,
                                 const std::filesystem::path &searchPath) const {
	if ((latestPlayOnly_ && entry.id <= playStartBoundary_) ||
	    (entry.level == LogLevel::LOG_INFO && !showInfo_) ||
	    (entry.level == LogLevel::LOG_WARNING && !showWarnings_) ||
	    (entry.level == LogLevel::LOG_ERROR && !showErrors_)) {
		return false;
	}

	return filter_.empty() || entry.message.find(filter_) != std::string::npos ||
	       PathUtils::MatchesPathSearch(entry.sourcePath, searchPath);
}

bool ConsolePanel::DrawFilters(const ImGuiSystem &ui) {
	ImGui::Checkbox("Info", &showInfo_);
	ui.SameLine();
	ImGui::Checkbox("Warnings", &showWarnings_);
	ui.SameLine();
	ImGui::Checkbox("Errors", &showErrors_);
	if (playStartBoundary_ != 0) {
		ui.SameLine();
		if (ImGui::Checkbox("Latest Play Run", &latestPlayOnly_)) {
			scrollRequested_ = true;
		}
		ImGui::SetItemTooltip("Show messages since the most recent Play or Restart attempt.");
	}
	const bool clearedSearch = ui.InputText("Search", filter_) && filter_.empty();
	ImGui::SetItemTooltip("Search message text or paste a source file path.");
	return clearedSearch;
}

const LogEntry *ConsolePanel::FindError(std::uint64_t id, std::optional<LogEntry> &retainedError) const {
	const auto found = std::ranges::find(entries_, id, &LogEntry::id);
	if (found != entries_.end()) {
		return &*found;
	}
	if (!retainedError || retainedError->id != id) {
		retainedError = Logger::GetLatestPlayError();
		if (!retainedError || retainedError->id != id) {
			retainedError = Logger::GetPlayFailure();
		}
	}
	return retainedError && retainedError->id == id ? &*retainedError : nullptr;
}

std::vector<ConsolePanel::MessageRow> ConsolePanel::BuildMessageRows(
    const std::filesystem::path &searchPath) const {
	std::vector<MessageRow> rows;
	rows.reserve(entries_.size());

	for (auto first = entries_.cbegin(); first != entries_.cend();) {
		const auto &head = *first;
		if (!MatchesFilter(head, searchPath)) {
			++first;
			continue;
		}

		auto last = first;
		while (last + 1 != entries_.cend()) {
			const auto &next = *(last + 1);
			if (next.level != head.level || next.message != head.message ||
			    next.sourcePath != head.sourcePath ||
			    (head.id <= playStartBoundary_ && next.id > playStartBoundary_)) {
				break;
			}
			++last;
		}
		rows.push_back({&head, &*last});
		first = last + 1;
	}
	return rows;
}

void ConsolePanel::DrawMessageRow(const ImGuiSystem &ui, const MessageRow &row,
                                  std::uint64_t retryPlayLogId, bool jumpToSelection,
                                  bool splitDetails, bool scrollToLatest) {
	const auto &head = *row.first;
	const auto &entry = *row.last;
	const auto count = row.last - row.first + 1;
	const bool selected = head.id <= selectedId_ && selectedId_ <= entry.id;
	const bool colored = entry.level != LogLevel::LOG_INFO;

	if (colored) {
		ImGui::PushStyleColor(ImGuiCol_Text,
		                      entry.level == LogLevel::LOG_ERROR
		                          ? ImVec4{1.0f, 0.4f, 0.4f, 1.0f}
		                          : ImVec4{1.0f, 0.8f, 0.3f, 1.0f});
	}

	auto title =
	    std::format("[{}] {}", entry.timestamp, LevelName(entry.level));
	if (count > 1) {
		title += std::format(" (x{})", count);
	}
	const auto label =
	    std::format("{}###ConsoleLog{}", title, head.id);
	const float messageOffset = ImGui::GetCursorPosX() +
	                            ImGui::CalcTextSize(title.c_str()).x +
	                            ImGui::GetStyle().ItemSpacing.x * 2.0f;

	const bool clicked = ui.Selectable(label.c_str(), selected);
	if (clicked) {
		// 同じログをまとめても、再試遊に対応する記録を選べるようにする。
		selectedId_ = head.id <= retryPlayLogId && retryPlayLogId <= entry.id
		                  ? retryPlayLogId
		                  : entry.id;
	}
	// 詳細欄が開いて一覧が縮んでも、選択した行を表示範囲に残す。
	if ((jumpToSelection && selected) || (clicked && !splitDetails)) {
		ImGui::SetScrollHereY(0.5f);
	}

	ImGui::SameLine(messageOffset);
	ui.Text(std::string_view{entry.message}.substr(
	    0, entry.message.find('\n')));
	if (scrollToLatest) {
		ImGui::SetScrollHereY(1.0f);
	}

	if (colored) {
		ImGui::PopStyleColor();
	}
}

std::optional<int> ConsolePanel::FindScrollRow(const std::vector<MessageRow> &rows,
                                                bool jumpToSelection, bool scrollToLatest) const {
	if (jumpToSelection) {
		const auto row = std::ranges::lower_bound(
		    rows, selectedId_, {}, [](const auto &value) { return value.last->id; });
		if (row != rows.end() && row->first->id <= selectedId_) {
			return static_cast<int>(row - rows.begin());
		}
	} else if (scrollToLatest && !rows.empty()) {
		return static_cast<int>(rows.size()) - 1;
	}
	return std::nullopt;
}

void ConsolePanel::DrawMessageList(const ImGuiSystem &ui,
                                   const std::vector<MessageRow> &rows,
                                   bool jumpToSelection, bool splitDetails,
                                   std::uint64_t retryPlayLogId) {
	const auto content = ui.GetContentSize();
	const bool splitDetails = selectedId_ != 0;
	const bool drawMessages = ui.BeginChild("ConsoleMessages", 0.0f,
	                                        splitDetails ? (std::max)(1.0f, content.y * 0.6f) : 0.0f);

	if (drawMessages) {
		const bool wasAtBottom = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1.0f;
		const auto lastVisible = rows.empty() ? 0 : rows.back().last->id;
		const bool followLatest =
		    scrollRequested_ || (wasAtBottom && lastVisible != lastVisibleId_);
		const bool scrollToLatest = !jumpToSelection && followLatest;
		if (rows.empty()) {
			ui.Text("No matching messages.");
		}

		ImGuiListClipper clipper;
		clipper.Begin(static_cast<int>(rows.size()), ImGui::GetTextLineHeightWithSpacing());
		if (const auto row = FindScrollRow(rows, jumpToSelection, scrollToLatest))
			clipper.IncludeItemByIndex(*row);

		while (clipper.Step()) {
			for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
				DrawMessageRow(ui, rows[row], retryPlayLogId, jumpToSelection, splitDetails,
				               scrollToLatest && rows[row].last->id == lastVisible);
			}
		}

		lastVisibleId_ = lastVisible;
		if (jumpToSelection || scrollToLatest) {
			scrollRequested_ = false;
		}
	}

	ui.EndChild();
}

namespace {
void DrawSourceLocation(const ImGuiSystem &ui, const LogEntry &selected,
                        const std::filesystem::path &sourcePath, bool hasLuaDiagnostic) {
	if (!selected.sourcePath.empty()) {
		auto location = PathUtils::ToUtf8(sourcePath);
		if (hasLuaDiagnostic) {
			auto absolute = PathUtils::ResolveFromExecutable(selected.sourcePath);
			absolute.make_preferred();
			const auto line = LuaScript::FindErrorLine(
			    PathUtils::ToUtf8(absolute), selected.message);
			if (line > 0) {
				location += std::format(":{}", line);
			}
		}
		ui.Text(location);
	}
}

void DrawRetryOptions(const ImGuiSystem &ui, std::uint64_t logId,
                      const std::filesystem::path &retryScene,
                      const std::optional<std::filesystem::path> &failedScene,
                      bool failedTestSave, ConsolePanel::Request &request) {
	if (failedScene) {
		if (ui.Button(failedScene->empty() ? "Select Failed Object" : "Open Failed Scene")) {
			request.logId = logId;
			request.openFailedScene = true;
		}
		if (!failedScene->empty()) {
			ImGui::SetItemTooltip("%s", PathUtils::ToUtf8(*failedScene).c_str());
		}
	}
	if (ui.Button("Play Scene Again")) {
		request.logId = logId;
		request.retryPlay = true;
	}
	ImGui::SetItemTooltip(failedTestSave ? "Start Play in %s. Right-click for retry options." : "Start Play in %s.",
	                      retryScene.empty() ? "the editing scene"
	                                         : PathUtils::ToUtf8(retryScene).c_str());
	if (failedTestSave) {
		ImGui::OpenPopupOnItemClick("ConsoleRetryPlayOptions");
		if (ImGui::BeginPopup("ConsoleRetryPlayOptions")) {
			if (ui.MenuItem("Play Without Test Save")) {
				request.logId = logId;
				request.retryPlay = true;
				request.playWithoutTestSave = true;
			}
			ImGui::SetItemTooltip("Retry the same scene without loading the test save for this run.");
			ImGui::EndPopup();
		}
	}
}

} // namespace

ConsolePanel::Request ConsolePanel::DrawDetails(
    const ImGuiSystem &ui, const LogEntry &selected, bool canEditScript, bool stopPlayToEdit,
    std::uint64_t retryPlayLogId, const std::filesystem::path &retryScene,
    const std::filesystem::path &retryScript, const std::optional<std::filesystem::path> &failedScene,
    bool failedTestSave, bool retained) {
	const bool drawDetails = ImGui::BeginChild(
	    "ConsoleDetails", {0.0f, 0.0f}, ImGuiChildFlags_Borders,
	    ImGuiWindowFlags_HorizontalScrollbar);

	Request request;
	if (drawDetails) {
		const bool canRetry = retryPlayLogId != 0 && selected.id == retryPlayLogId;
		const auto &sourcePath = canRetry && !retryScript.empty()
		                             ? retryScript : selected.sourcePath;
		const bool isLua = PathUtils::HasExtension(selected.sourcePath, ".lua");
		const bool hasLuaDiagnostic = isLua && selected.level == LogLevel::LOG_ERROR;
		if (isLua && canEditScript) {
			if (ui.Button(stopPlayToEdit ? "Stop and Edit Script" : "Edit Script")) {
				request.path = sourcePath;
				if (hasLuaDiagnostic) {
					request.diagnostic = selected.message;
					request.diagnosticPath = selected.sourcePath;
				}
			}
			ImGui::SetItemTooltip("%s",
			                      PathUtils::ToUtf8(sourcePath).c_str());
		}

		if (canRetry)
			DrawRetryOptions(ui, selected.id, retryScene, failedScene, failedTestSave, request);

		if (retained) {
			ui.Text(std::format("[{}] {} (outside recent messages)",
			                    selected.timestamp, LevelName(selected.level)));
		}
		DrawSourceLocation(ui, selected, sourcePath, hasLuaDiagnostic);
		ui.Text(selected.message);
	}

	ImGui::EndChild();
	return request;
}

ConsolePanel::Request ConsolePanel::Draw(const ImGuiSystem &ui,
                                         bool canEditScript,
                                         bool stopPlayToEdit,
                                         std::uint64_t retryPlayLogId,
                                         const std::filesystem::path &retryScene,
                                         const std::filesystem::path &retryScript,
                                         const std::optional<std::filesystem::path> &failedScene,
                                         bool failedTestSave) {
	if (!open_) {
		return {};
	}

	ImGui::SetNextWindowSize({720.0f, 420.0f}, ImGuiCond_FirstUseEver);

	if (focusRequested_) {
		ImGui::SetNextWindowCollapsed(false);
		ImGui::SetNextWindowFocus();
		focusRequested_ = false;
	}

	if (!ImGui::Begin("Console", &open_)) {
		ImGui::End();
		return {};
	}

	Logger::ReadEntries(revision_, entries_);

	const bool clearedSearch = DrawFilters(ui);
	auto searchPath = PathUtils::FromPathSearch(filter_);
	std::optional<LogEntry> retainedError;

	const auto requested = std::exchange(requestedPlayErrorId_, 0);
	const auto *jumpError = requested != 0 ? FindError(requested, retainedError) : nullptr;
	if (jumpError) {
		latestPlayOnly_ = jumpError->id > playStartBoundary_;
		showErrors_ = true;
		if (!MatchesFilter(*jumpError, searchPath)) {
			filter_.clear();
			searchPath.clear();
		}
		selectedId_ = jumpError->id;
	} else if (requested != 0) {
		selectedId_ = 0;
		ui.Text("That play error is no longer in Console.");
	}

	const bool jumpToSelection = jumpError ||
	                             (clearedSearch && selectedId_ != 0);

	const auto rows = BuildMessageRows(searchPath);

	const bool splitDetails = selectedId_ != 0;
	DrawMessageList(ui, rows, jumpToSelection, splitDetails, retryPlayLogId);

	const LogEntry *selected = selectedId_ == 0 ? nullptr : FindError(selectedId_, retainedError);
	if (!selected || !MatchesFilter(*selected, searchPath)) {
		selectedId_ = 0;
		ImGui::End();
		return {};
	}
	if (!splitDetails) {
		ImGui::End();
		return {};
	}

	const auto request = DrawDetails(ui, *selected, canEditScript, stopPlayToEdit,
	                                 retryPlayLogId, retryScene, retryScript, failedScene,
	                                 failedTestSave, retainedError && selected == &*retainedError);
	ImGui::End();
	return request;
}
