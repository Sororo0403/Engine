#include "dialogs/GameExportResultDialog.h"
#include "gameplay/GameConfig.h"
#include "gameplay/GameLaunchArguments.h"
#include "gameplay/SceneRunDiagnostics.h"
#include "graphics/ui/ImGuiSystem.h"
#include "platform/windows/PathUtils.h"
#include "platform/windows/ShellUtils.h"
#include <Windows.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <fstream>
#include <imgui.h>
#include <limits>
#include <string_view>
#include <system_error>
#include <utility>

namespace {
constexpr auto kGameLogPath = L"logs/Engine.log";
constexpr auto kLogRefreshInterval = std::chrono::milliseconds{500};
constexpr std::streamoff kLogReadLimit = 64 * 1024;
constexpr std::string_view kErrorLogPrefix = " [ERROR] ";
constexpr std::string_view kStartupLoadError = SceneRunDiagnostics::StartupLoad;
constexpr std::string_view kStartupPrepareError = SceneRunDiagnostics::StartupPrepare;
constexpr std::string_view kDestinationLoadError = SceneRunDiagnostics::DestinationLoad;
constexpr std::string_view kSourceObjectPrefix = SceneRunDiagnostics::SourceObject;

/// <summary>
/// 診断の末尾から詳細行を一つ取得する
/// </summary>
std::string_view TakeLastDiagnosticDetail(std::string_view &diagnostic) {
	const auto end = diagnostic.find_last_not_of("\r\n");
	if (end == std::string_view::npos) {
		return {};
	}
	const auto newline = diagnostic.rfind('\n', end);
	if (newline == std::string_view::npos) {
		return {};
	}
	const auto detail = diagnostic.substr(newline + 1, end - newline);
	diagnostic = diagnostic.substr(0, newline);
	return detail;
}

/// <summary>
/// 診断の末尾に記録された編集元オブジェクトIDを取得する
/// </summary>
SceneObjectId ReadSourceObjectId(std::string_view detail) {
	if (!detail.starts_with(kSourceObjectPrefix)) {
		return 0;
	}
	const auto value = detail.substr(kSourceObjectPrefix.size());
	const auto end = value.data() + value.size();
	SceneObjectId id = 0;
	const auto result = std::from_chars(value.data(), end, id);
	return result.ec == std::errc{} && result.ptr == end ? id : 0;
}

/// <summary>
/// Loggerのヘッダーを持つ行からログレベルを取得する
/// </summary>
std::string_view LogLevelPrefix(std::string_view line) {
	const auto timestampEnd = line.find(']');
	return line.starts_with('[') && timestampEnd != std::string_view::npos
	           ? line.substr(timestampEnd + 1)
	           : std::string_view{};
}

/// <summary>
/// ログに記録されたシーンのパスを配布フォルダ内に限定して解決する
/// </summary>
std::filesystem::path ResolveLogScene(const std::filesystem::path &directory,
                                      std::string_view scenePath) {
	if (scenePath.empty()) {
		return {};
	}
	try {
		const auto path = PathUtils::FromUtf8(scenePath);
		if (path.empty() || (path.has_root_path() && !path.is_absolute()) ||
		    !PathUtils::HasExtension(path, ".json")) {
			return {};
		}
		const auto root = std::filesystem::canonical(directory);
		const auto target = std::filesystem::weakly_canonical(directory / path);
		const auto relative = PathUtils::RelativeInside(root, target);
		if (relative.empty() || !std::ranges::all_of(relative, PathUtils::IsValidFileName)) {
			return {};
		}
		return target;
	} catch (const std::exception &) {
		return {};
	}
}

/// <summary>
/// ログ項目の見出しから重要度を取得する
/// </summary>
std::optional<LogLevel> ParseLogLevel(std::string_view line) {
	const auto prefix = LogLevelPrefix(line);
	if (prefix.starts_with(" [INFO] ")) {
		return LogLevel::LOG_INFO;
	}
	if (prefix.starts_with(" [WARNING] ")) {
		return LogLevel::LOG_WARNING;
	}
	if (prefix.starts_with(kErrorLogPrefix)) {
		return LogLevel::LOG_ERROR;
	}
	return std::nullopt;
}

/// <summary>
/// 表示中のログを行単位で走査する。行末の改行を含み、処理がfalseを返したら停止する
/// </summary>
void VisitLogLines(std::string_view log, const auto &visit) {
	for (std::size_t start = 0; start < log.size();) {
		const auto newline = log.find('\n', start);
		const auto end = newline == std::string_view::npos ? log.size() : newline + 1;
		if (!visit(start, log.substr(start, end - start))) {
			return;
		}
		start = end;
	}
}

/// <summary>
/// 指定の重要度以上の見出しと、それに続く詳細行を取り出す
/// </summary>
std::string FilterLogLevel(std::string_view log, LogLevel minimumLevel) {
	std::string result;
	bool includeLine = false;
	VisitLogLines(log, [&](std::size_t, std::string_view line) {
		if (const auto level = ParseLogLevel(line)) {
			includeLine = *level >= minimumLevel;
		}
		if (includeLine) {
			result.append(line);
		}
		return true;
	});
	return result;
}

/// <summary>
/// エラーから始まるページで、時刻と重要度を除いた診断を次のログ見出しまで返す
/// </summary>
std::string_view LeadingLogError(std::string_view log) {
	const auto heading = LogLevelPrefix(log.substr(0, log.find('\n')));
	if (!heading.starts_with(kErrorLogPrefix)) {
		return {};
	}

	log.remove_prefix(static_cast<std::size_t>(heading.data() - log.data()));
	auto end = log.size();
	VisitLogLines(log, [&](std::size_t offset, std::string_view line) {
		if (offset != 0 && ParseLogLevel(line)) {
			end = offset;
			return false;
		}
		return true;
	});
	const auto entry = log.substr(0, end);
	return entry.substr(kErrorLogPrefix.size());
}
}

void GameExportResultDialog::Show(std::filesystem::path directory,
                                  const std::filesystem::path &projectRoot,
                                  std::vector<GameExporter::SceneSource> sources,
                                  GameExporter::PackageMetadata package) {
	directory_ = std::move(directory);
	auto [run, inserted] = runs_.try_emplace(directory_);
	if (!inserted && run->second.sourcePackageId != package.id &&
	    run->second.launchedPackageId != package.id &&
	    !run->second.process.IsTracking()) {
		runs_.erase(run);
		run = runs_.try_emplace(directory_).first;
	}
	run->second.sourceProjectRoot = projectRoot;
	run->second.sceneSources = std::move(sources);
	run->second.sourcePackageId = std::move(package.id);
	error_.clear();
	GameConfig config;
	ReloadGameSettings(config, package.supportsFreshStart);
	if (run->second.showLog) {
		RefreshLog();
	}
	opening_ = true;
}

void GameExportResultDialog::OnAssetsMoved(
    std::span<const std::pair<std::filesystem::path, std::filesystem::path>> moves) {
	for (auto &[directory, run] : runs_) {
		for (auto &scene : run.sceneSources) {
			scene.sourcePath = PathUtils::AfterMove(scene.sourcePath, moves);
		}
	}
}

void GameExportResultDialog::ReloadGameSettings(GameConfig &config, bool supportsFreshStart) {
	supportsFreshStart_ = false;
	const auto path = directory_ / L"game.json";
	if (!config.Load(path, packageSettingsError_)) {
		packageSettingsError_ = std::format("Could not load {}: {}",
		                                    PathUtils::ToUtf8(path), packageSettingsError_);
		return;
	}

	supportsFreshStart_ = config.HasPersistentScriptSettings() && supportsFreshStart;
}

namespace {

std::string PrepareLogText(std::string text, std::istream &input,
                           bool partialLine, bool truncatedCrashLog) {
	if (truncatedCrashLog && text.back() != '\n') {
		// 表示上限が行の途中なら、不完全な行を取り除く。
		if (const auto newline = text.rfind('\n'); newline != std::string::npos) {
			text.resize(newline + 1);
		} else if ((input.peek() & 0xc0) == 0x80) {
			// 1行が上限を超える場合は、末尾の不完全なUTF-8文字だけを除く。
			auto last = text.size() - 1;
			while (last > 0 && (text[last] & 0xc0) == 0x80) {
				--last;
			}
			text.resize(last);
		}
	}
	if (partialLine) {
		// 先頭が行の途中なら取り除く。長い1行ではUTF-8の継続バイトだけ除く。
		const auto newline = text.find('\n');
		if (newline != std::string::npos && newline + 1 < text.size()) {
			text.erase(0, newline + 1);
		} else {
			const auto firstByte = std::ranges::find_if(text, [](unsigned char byte) {
				return (byte & 0xc0) != 0x80;
			});
			text.erase(text.begin(), firstByte);
		}
	}
	if (text.find('\0') == std::string::npos) {
		return text;
	}
	std::string escaped;
	escaped.reserve(text.size());
	for (const char byte : text) {
		if (byte == '\0')
			escaped += "\\0";
		else
			escaped += byte;
	}
	return escaped;
}

} // namespace

bool GameExportResultDialog::UpdateLogText(std::string text) {
	if (log_ == text) {
		return false;
	}
	log_ = std::move(text);
	filteredLogLevel_.reset();
	filteredLog_.clear();
	return true;
}

bool GameExportResultDialog::RefreshLog() {
	auto &run = runs_.at(directory_);
	nextLogRefresh_ = std::chrono::steady_clock::now() + kLogRefreshInterval;
	logError_.clear();
	logTruncated_ = false;
	const auto path = directory_ / kGameLogPath;
	std::ifstream input(path, std::ios::binary | std::ios::ate);
	const auto end = static_cast<std::streamoff>(input.tellg());
	if (end < 0) {
		std::error_code status;
		if (!std::filesystem::exists(path, status) && !status) {
			if (run.logStart)
				*run.logStart = 0;
			run.logErrorOffset.reset();
			logError_ = "Game log hasn't been created yet.";
		} else {
			logError_ = "Could not read the game log.";
		}
		return UpdateLogText({});
	}
	if (run.logStart && *run.logStart > static_cast<std::uintmax_t>(end)) {
		// ログが切り詰められた場合は、新しいファイルの先頭から表示する。
		*run.logStart = 0;
		run.logErrorOffset.reset();
	}
	const auto firstIncluded = static_cast<std::streamoff>(run.logStart.value_or(0));
	const auto available = end - firstIncluded;
	if (run.logErrorOffset &&
	    *run.logErrorOffset >= static_cast<std::uintmax_t>(available)) {
		run.logErrorOffset.reset();
	}
	const auto start = run.logErrorOffset
	                       ? firstIncluded + static_cast<std::streamoff>(*run.logErrorOffset)
	                       : end - (std::min)(available, kLogReadLimit);
	const auto size = (std::min)(end - start, kLogReadLimit);
	const bool showingLogTail = !run.logErrorOffset && start > firstIncluded;
	bool partialLine = false;
	if (showingLogTail) {
		input.seekg(start - 1);
		partialLine = input.get() != '\n';
	} else {
		input.seekg(start);
	}
	std::string text(static_cast<std::size_t>(size), '\0');
	if (size > 0 && !input.read(text.data(), size)) {
		logError_ = "Could not read the game log.";
		return UpdateLogText({});
	}

	logTruncated_ = showingLogTail;
	return UpdateLogText(PrepareLogText(std::move(text), input, partialLine,
	                                run.logErrorOffset && size < end - start));
}

bool GameExportResultDialog::OpenLogAtCrashCause() {
	auto &run = runs_.at(directory_);
	std::ifstream input(directory_ / kGameLogPath, std::ios::binary | std::ios::ate);
	const auto end = static_cast<std::streamoff>(input.tellg());
	if (end < 0) {
		return false;
	}
	// ログが切り詰められた場合は、検索と表示で新しい先頭を使う。
	if (run.logStart && *run.logStart > static_cast<std::uintmax_t>(end))
		*run.logStart = 0;
	const auto start = static_cast<std::streamoff>(run.logStart.value_or(0));
	input.seekg(start);
	std::optional<std::uintmax_t> match;
	std::optional<std::uintmax_t> summary;
	// 見出しだけを読み取り、長い詳細行でもメモリ使用量を抑える。
	std::array<char, 128> prefix{};
	for (auto offset = start; offset < end;) {
		input.getline(prefix.data(), prefix.size());
		if (input.bad())
			break;
		if (input.fail() && !input.eof()) {
			input.clear();
			input.ignore((std::numeric_limits<std::streamsize>::max)(), '\n');
		}
		auto heading = LogLevelPrefix(prefix.data());
		if (heading.starts_with(kErrorLogPrefix)) {
			heading.remove_prefix(kErrorLogPrefix.size());
			const auto position = static_cast<std::uintmax_t>(offset - start);
			// 異常終了時の自動表示では、原因がある場合に終了・初期化の通知を優先しない。
			if (heading.starts_with("Engineを異常終了しました。") ||
			    heading.starts_with("シーンの初期化に失敗しました。")) {
				summary = position;
			} else {
				match = position;
			}
		}
		const auto next = static_cast<std::streamoff>(input.tellg());
		if (next <= offset)
			break;
		offset = next;
	}
	if (input.bad()) {
		return false;
	}
	if (!match) {
		match = summary;
	}
	if (!match) {
		return false;
	}

	error_.clear();
	run.logErrorOffset = *match;
	RefreshLog();
	return true;
}

bool GameExportResultDialog::CheckTestSaveAvailable(
    const std::filesystem::path &testSavePath) {
	for (const auto &[directory, other] : runs_) {
		if (directory == directory_ || !other.process.IsTracking() || other.testSavePath.empty()) {
			continue;
		}
		if (CompareStringOrdinal(testSavePath.c_str(), -1,
		                         other.testSavePath.c_str(), -1, TRUE) != CSTR_EQUAL) {
			continue;
		}
		std::optional<std::uint32_t> exitCode;
		std::string processError;
		if (!other.process.Poll(exitCode, processError) || !exitCode) {
			error_ = "Another export is using this test save. Close it, or right-click Run Game and choose Run Without Save Data.\n" +
			         PathUtils::ToUtf8(directory);
			return false;
		}
	}
	return true;
}

void GameExportResultDialog::SetLaunchLogOffset(
    GameRun &run, std::uintmax_t size, const std::error_code &status) {
	run.logStart.reset();
	if (!status)
		run.logStart = size;
	else if (status == std::errc::no_such_file_or_directory)
		run.logStart = 0;
	run.logErrorOffset.reset();
}

bool GameExportResultDialog::StartGame(bool freshStart) {
	auto &run = runs_.at(directory_);
	auto package = GameExporter::ReadPackageMetadata(directory_);
	GameConfig config;
	ReloadGameSettings(config, package.supportsFreshStart);
	if (freshStart && !supportsFreshStart_ && packageSettingsError_.empty()) {
		error_ = "This export does not support running without save data.";
		return false;
	}
	auto testSavePath = !freshStart && supportsFreshStart_
	                        ? config.GetScriptSettingsPath(GameScriptSaveLocation::EDITOR_TEST)
	                        : std::filesystem::path{};
	if (!testSavePath.empty()) {
		testSavePath.make_preferred();
		if (!CheckTestSaveAvailable(testSavePath))
			return false;
	}
	run.launchedPackageId = std::move(package.id);
	auto launchError = packageSettingsError_;
	run.failedSourceObject = 0;
	run.startupScenePath.clear();
	run.launchFailurePath.clear();
	run.destinationFailurePath.clear();
	run.runningSceneFailurePath.clear();
	run.testSavePath.clear();
	error_.clear();
	if (launchError.empty()) {
		const auto scenePath = directory_ / config.scenePath;
		run.startupScenePath = config.scenePath;
		std::error_code status;
		if (!std::filesystem::is_regular_file(scenePath, status)) {
			run.launchFailurePath = scenePath;
			launchError = std::format(
			    "The startup scene is missing or unavailable: {}",
			    PathUtils::ToUtf8(scenePath));
		}
	}
	if (!launchError.empty()) {
		run.launchFailed = true;
		run.status = std::move(launchError);
		return false;
	}
	// 起動後すぐにログが追記されても、今回の行を落とさないよう先に記録する。
	std::error_code status;
	const auto size = std::filesystem::file_size(directory_ / kGameLogPath, status);
	run.launchFailed = !run.process.Start(directory_ / L"Game.exe", launchError,
	                                      freshStart ? GameLaunchArguments::EditorFresh
	                                                 : GameLaunchArguments::EditorTest);
	if (run.launchFailed) {
		run.status = "Could not launch Game.exe: " + launchError;
		return false;
	}

	run.status.clear();
	// game.jsonが後から変わっても、実際に使用した保存先で競合を判定する。
	run.testSavePath = std::move(testSavePath);
	SetLaunchLogOffset(run, size, status);
	if (run.showLog)
		RefreshLog();
	return run.showLog;
}

void GameExportResultDialog::ReadCrashLocation(GameRun &run) {
	auto diagnostic = LeadingLogError(log_);
	// ログの先頭行が起動時に記録したシーンと一致する場合だけ、その場所を案内する。
	const auto heading = diagnostic.substr(0, diagnostic.find_first_of("\r\n"));
	const auto startupPrefix = heading.starts_with(kStartupPrepareError)
	                               ? kStartupPrepareError : kStartupLoadError;
	if (!run.startupScenePath.empty() && heading.starts_with(startupPrefix)) {
		const auto startup = PathUtils::ToUtf8(run.startupScenePath);
		if (heading.substr(startupPrefix.size()) == startup) {
			run.launchFailurePath = ResolveLogScene(directory_, startup);
		}
	}
	// 診断の末尾にはシーンのパスと、その後に物体IDが付くことがある。
	const auto lastDetail = TakeLastDiagnosticDetail(diagnostic);
	const auto pathDetail = lastDetail.starts_with(kSourceObjectPrefix)
	                            ? TakeLastDiagnosticDetail(diagnostic) : lastDetail;

	constexpr std::string_view destinationPrefix = SceneRunDiagnostics::Destination;
	constexpr std::string_view runningPrefix = SceneRunDiagnostics::Running;
	if (heading.starts_with(kDestinationLoadError)) {
		run.destinationFailurePath =
		    ResolveLogScene(directory_, heading.substr(kDestinationLoadError.size()));
	} else if (pathDetail.starts_with(destinationPrefix)) {
		run.destinationFailurePath =
		    ResolveLogScene(directory_, pathDetail.substr(destinationPrefix.size()));
	}
	if (run.launchFailurePath.empty() && run.destinationFailurePath.empty() &&
	    pathDetail.starts_with(runningPrefix)) {
		run.runningSceneFailurePath =
		    ResolveLogScene(directory_, pathDetail.substr(runningPrefix.size()));
	}

	const bool hasObjectDetails =
	    run.destinationFailurePath.empty() && run.runningSceneFailurePath.empty()
	        ? heading.starts_with(kStartupPrepareError)
	        : !heading.starts_with(kDestinationLoadError);
	if (hasObjectDetails) {
		run.failedSourceObject = ReadSourceObjectId(lastDetail);
	}
}

bool GameExportResultDialog::UpdateGameProcess(bool &jumpToBeginning,
                                               bool &jumpToLatest) {
	auto &run = runs_.at(directory_);
	if (!run.process.IsTracking())
		return false;

	std::optional<std::uint32_t> exitCode;
	std::string error;
	if (!run.process.Poll(exitCode, error)) {
		run.status = std::move(error);
		run.process.Reset();
		return false;
	}
	if (!exitCode)
		return false;

	run.process.Reset();
	if (*exitCode == 0) {
		run.status = "Game exited normally.";
		if (run.showLog)
			RefreshLog();
		return run.showLog;
	}
	run.status = std::format("Game exited with code 0x{:08X}.", *exitCode);
	run.showLog = true;
	if (run.logStart && OpenLogAtCrashCause()) {
		ReadCrashLocation(run);
		jumpToBeginning = true;
		return true;
	}
	run.logErrorOffset.reset();
	RefreshLog();
	jumpToLatest = true;
	return true;
}

const std::filesystem::path &GameExportResultDialog::DrawRunStatus(
    const ImGuiSystem &ui, const GameRun &run) const {
	if (run.process.IsTracking())
		ui.Text("Game process running.");
	else if (!run.status.empty())
		ImGui::TextWrapped("%s", run.status.c_str());

	if (!packageSettingsError_.empty() && packageSettingsError_ != run.status) {
		ImGui::TextWrapped("%s", packageSettingsError_.c_str());
	}

	if (!run.launchFailed && !run.launchFailurePath.empty()) {
		const auto path = PathUtils::ToUtf8(run.launchFailurePath);
		ImGui::TextWrapped("Startup error path: %s", path.c_str());
	}

	const bool destinationFailed = !run.destinationFailurePath.empty();
	const auto &failedRuntimeScene = destinationFailed ? run.destinationFailurePath
	                                                  : run.runningSceneFailurePath;
	if (!failedRuntimeScene.empty()) {
		const auto path = PathUtils::ToUtf8(failedRuntimeScene);
		ImGui::TextWrapped(destinationFailed ? "Destination scene: %s" : "Running scene: %s",
		                   path.c_str());
	}
	return failedRuntimeScene;
}

void GameExportResultDialog::DrawSourceSceneButton(
    const ImGuiSystem &ui, const GameRun &run, const std::filesystem::path &sourcePath) {
	std::error_code status;
	if (ui.Button("Open Source Scene")) {
		if (GameExporter::ReadPackageMetadata(directory_).id != run.sourcePackageId) {
			error_ = "The export has changed. Reopen it from the File menu before opening a source scene.";
		} else if (!std::filesystem::is_regular_file(sourcePath, status)) {
			error_ = "The source scene is unavailable: " + PathUtils::ToUtf8(sourcePath);
		} else {
			requestedSourceScene_ = sourcePath;
			requestedSourceObject_ = run.failedSourceObject;
		}
	}
	if (ImGui::BeginItemTooltip()) {
		ImGui::TextUnformatted(PathUtils::ToUtf8(sourcePath).c_str());
		ImGui::EndTooltip();
	}
}

void GameExportResultDialog::DrawOpenSourceScene(
    const ImGuiSystem &ui, const GameRun &run, const std::filesystem::path &projectRoot,
    const std::filesystem::path &failedRuntimeScene) {
	requestedSourceScene_.clear();
	requestedSourceObject_ = 0;
	const bool canOpenSource = run.sourceProjectRoot == projectRoot && !run.sourcePackageId.empty() &&
	                           !run.sceneSources.empty();
	const auto &failedScene = failedRuntimeScene.empty() ? run.launchFailurePath : failedRuntimeScene;
	if (!failedScene.empty() && canOpenSource &&
	    run.launchedPackageId == run.sourcePackageId) {
		std::error_code status;
		const auto root = std::filesystem::canonical(directory_, status);
		auto path = std::filesystem::weakly_canonical(failedScene, status);
		if (!root.empty() && !status) {
			path.make_preferred();
			for (const auto &[packagedPath, sourcePath] : run.sceneSources) {
				auto exportedPath = (root / packagedPath).lexically_normal();
				exportedPath.make_preferred();
				if (CompareStringOrdinal(path.c_str(), -1, exportedPath.c_str(), -1, TRUE) != CSTR_EQUAL ||
				    !std::filesystem::is_regular_file(sourcePath, status)) {
					continue;
				}
				DrawSourceSceneButton(ui, run, sourcePath);
				break;
			}
		}
	}
}

void GameExportResultDialog::DrawRunButtons(const ImGuiSystem &ui, const GameRun &run,
                                          bool &jumpToLatest) {
	ui.BeginDisabled(run.process.IsTracking());
	if (ui.Button("Run Game")) {
		jumpToLatest |= StartGame();
	}
	if (supportsFreshStart_) {
		ImGui::SetItemTooltip("Runs with separate Editor test save data. Right-click for launch options.");
		if (!run.process.IsTracking())
			ImGui::OpenPopupOnItemClick("ExportRunOptions");
		if (ImGui::BeginPopup("ExportRunOptions")) {
			if (ui.MenuItem("Run Without Save Data")) {
				jumpToLatest |= StartGame(true);
			}
			ImGui::SetItemTooltip("Start with default progress. This run will not read or write save data.");
			ImGui::EndPopup();
		}
	}
	ui.EndDisabled();
}

void GameExportResultDialog::DrawLogContents(
    const ImGuiSystem &ui, const GameRun &run, const std::string &displayedLog,
    bool jumpToBeginning, bool jumpToLatest, bool changedLevel, bool refreshedLog) {
	if (displayedLog.empty()) {
		ui.Text("No matching log entries.");
	} else if (ui.BeginChild("GameLog", 570.0f, 210.0f)) {
		const bool wasAtBottom =
		    ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1.0f;
		ImGui::PushTextWrapPos();
		ui.Text(displayedLog);
		ImGui::PopTextWrapPos();
		if (jumpToBeginning || (changedLevel && !jumpToLatest)) {
			ImGui::SetScrollY(0.0f);
		} else if (!run.logErrorOffset &&
		    (jumpToLatest || (refreshedLog && wasAtBottom))) {
			ImGui::SetScrollHereY(1.0f);
		}
	}
	if (!displayedLog.empty())
		ui.EndChild();
}

void GameExportResultDialog::DrawGameLog(const ImGuiSystem &ui, GameRun &run,
                                       bool jumpToBeginning, bool jumpToLatest,
                                       bool refreshedLog) {
	if (run.launchFailed) {
		ui.Text("Previous game log. The latest attempt did not start.");
	}
	if (run.process.IsTracking() &&
	    std::chrono::steady_clock::now() >= nextLogRefresh_) {
		refreshedLog |= RefreshLog();
	}

	if (!logError_.empty()) {
		ui.Text(logError_);
	} else if (log_.empty()) {
		ui.Text(run.logStart ? "No log messages since Run Game yet."
		                         : "Game log is empty.");
	} else {
		constexpr std::array levelLabels{"All Messages", "Warnings and Errors", "Errors Only"};
		auto levelIndex = static_cast<int>(run.minimumLogLevel);
		ImGui::SetNextItemWidth(190.0f);
		const bool changedLevel = ImGui::Combo("Log Level", &levelIndex, levelLabels.data(),
		                                     static_cast<int>(levelLabels.size()));
		run.minimumLogLevel = static_cast<LogLevel>(levelIndex);
		ImGui::SetItemTooltip("Filter the displayed log by severity.");
		const bool filterByLevel = run.minimumLogLevel != LogLevel::LOG_INFO;
		if (filterByLevel && filteredLogLevel_ != run.minimumLogLevel) {
			filteredLog_ = FilterLogLevel(log_, run.minimumLogLevel);
			filteredLogLevel_ = run.minimumLogLevel;
		}
		const auto &displayedLog = filterByLevel ? filteredLog_ : log_;

		if (logTruncated_) {
			ui.Text("Showing the end of the game log.");
		}
		DrawLogContents(ui, run, displayedLog, jumpToBeginning, jumpToLatest,
		                changedLevel, refreshedLog);
	}
}

GameExportResultAction GameExportResultDialog::Draw(const ImGuiSystem &ui,
                                                     const std::filesystem::path &projectRoot) {
	constexpr auto title = "Game Export###GameExportResultDialog";

	if (opening_) {
		ui.OpenPopup(title);
		opening_ = false;
	}

	ImGui::SetNextWindowSize({600, 0}, ImGuiCond_Appearing);

	if (!ui.BeginPopupModal(title)) {
		return GameExportResultAction::NONE;
	}

	ImGui::TextWrapped("%s", PathUtils::ToUtf8(directory_).c_str());

	auto &run = runs_.at(directory_);
	bool jumpToBeginning = false;
	bool jumpToLatest = false;
	bool refreshedLog = UpdateGameProcess(jumpToBeginning, jumpToLatest);
	const auto &failedRuntimeScene = DrawRunStatus(ui, run);

	DrawOpenSourceScene(ui, run, projectRoot, failedRuntimeScene);

	if (!error_.empty()) {
		ImGui::TextWrapped("%s", error_.c_str());
	}
	if (ui.Button("Open Output Folder")) {
		ShellUtils::OpenDirectory(directory_, error_);
	}
	ImGui::SetItemTooltip("The game log is in logs/Engine.log.");

	ui.SameLine();

	DrawRunButtons(ui, run, jumpToLatest);

	ui.SameLine();
	if (ui.Checkbox("Game Log", run.showLog) && run.showLog) {
		run.logErrorOffset.reset();
		RefreshLog();
		jumpToBeginning = false;
		jumpToLatest = true;
	}
	ui.SameLine();
	const bool close = ui.Button("Close") || ImGui::IsKeyPressed(ImGuiKey_Escape, false);

	if (run.showLog)
		DrawGameLog(ui, run, jumpToBeginning, jumpToLatest, refreshedLog);

	auto action = GameExportResultAction::NONE;
	if (close) {
		action = GameExportResultAction::CLOSE;
	} else if (!requestedSourceScene_.empty()) {
		action = GameExportResultAction::OPEN_SOURCE_SCENE;
	}
	if (action != GameExportResultAction::NONE) {
		ui.CloseCurrentPopup();
	}
	ui.EndPopup();
	return action;
}
