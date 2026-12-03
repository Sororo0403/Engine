#include "panels/SceneCheckPanel.h"
#include "assets/SceneAssetValidation.h"
#include "graphics/ui/ImGuiSystem.h"
#include "platform/windows/PathUtils.h"
#include "platform/windows/ShellUtils.h"
#include "scene/Scene.h"
#include <algorithm>
#include <exception>
#include <imgui.h>
#include <iterator>
#include <string_view>

void SceneCheckPanel::Show() {
	open_ = true;
	checkRequested_ = true;
	focusRequested_ = true;
}

void SceneCheckPanel::RequestRecheckIfOpen() {
	checkRequested_ = open_;
}

void SceneCheckPanel::Reset() {
	*this = SceneCheckPanel{};
}

void SceneCheckPanel::OnSceneOpened(const std::filesystem::path &previous,
                                   const std::filesystem::path &current) {
	if (!previous.empty() && !current.empty() && PathUtils::IsSameFile(previous, current)) {
		// 同じシーンでは前回の指摘と照合するため一覧を残す。
		RequestRecheckIfOpen();
		return;
	}

	const bool wasOpen = open_;
	Reset();
	open_ = wasOpen;
	RequestRecheckIfOpen();
}

void SceneCheckPanel::OnAssetsMoved(
    std::span<const std::pair<std::filesystem::path, std::filesystem::path>> moves) {
	auto path = PathUtils::FromPathSearch(filter_);
	if (path.is_absolute()) {
		path = path.lexically_normal();
		if (!path.has_filename() && path.has_relative_path()) {
			path = path.parent_path();
		}
		const auto relocated = PathUtils::AfterMove(path, moves);
		if (relocated.native() != path.native()) {
			filter_ = PathUtils::ToUtf8(relocated);
		}
	}
	for (auto &issue : issues_) {
		issue.assetPath = PathUtils::AfterMove(issue.assetPath, moves);
		issue.modelPath = PathUtils::AfterMove(issue.modelPath, moves);
	}
	RequestRecheckIfOpen();
}

void SceneCheckPanel::Check(const Scene &scene, const CameraPose &fallback,
                            std::span<const GameActionBinding> bindings) {
	auto issues = SceneValidation::Inspect(scene, fallback);
	auto inputs = SceneValidation::InspectInputs(scene, bindings);
	issues.insert(issues.end(), std::make_move_iterator(inputs.begin()),
	              std::make_move_iterator(inputs.end()));
	auto assets = SceneAssetValidation::Inspect(scene);
	issues.insert(issues.end(), std::make_move_iterator(assets.begin()),
	              std::make_move_iterator(assets.end()));

	if (issues.size() < 2)
		filter_.clear();
	scrollToIssue_.reset();
	if (lastIssue_ && *lastIssue_ < issues_.size()) {
		const auto searchPath = PathUtils::FromPathSearch(filter_);
		const auto &previous = issues_[*lastIssue_];
		const auto found = std::ranges::find_if(issues, [&](const auto &issue) {
			return issue.objectId == previous.objectId &&
			       issue.destinationObjectId == previous.destinationObjectId &&
			       issue.modelPath == previous.modelPath &&
			       issue.assetPath == previous.assetPath &&
			       issue.message == previous.message &&
			       MatchesFilter(issue, scene, searchPath);
		});
		if (found != issues.end()) {
			scrollToIssue_ = static_cast<std::size_t>(found - issues.begin());
		}
	}
	lastIssue_ = scrollToIssue_;
	issues_.swap(issues);
	error_.clear();
	assetActionError_.clear();
	checked_ = true;
}

bool SceneCheckPanel::MatchesFilter(const SceneValidationIssue &issue,
                                    const Scene &scene,
                                    const std::filesystem::path &searchPath) const {
	if (filter_.empty() || issue.message.find(filter_) != std::string::npos) {
		return true;
	}
	if (PathUtils::MatchesPathSearch(issue.assetPath, searchPath) ||
	    PathUtils::MatchesPathSearch(issue.modelPath, searchPath)) {
		return true;
	}

	const auto matchesId = [&](SceneObjectId id) {
		return id != 0 && std::to_string(id).find(filter_) != std::string::npos;
	};
	if (matchesId(issue.objectId) || matchesId(issue.destinationObjectId)) {
		return true;
	}

	const auto *object = scene.FindObject(issue.objectId);

	if (!object) {
		return false;
	}

	const std::string_view name = object->name.empty()
	                                  ? std::string_view{"Object"}
	                                  : std::string_view{object->name};
	return name.find(filter_) != std::string_view::npos;
}

SceneCheckPanel::Request
SceneCheckPanel::Draw(const ImGuiSystem &ui, const Scene &scene,
                      const CameraPose &fallback,
                      std::span<const GameActionBinding> bindings,
                      std::uint64_t editStateId) {
	if (!open_) {
		return {};
	}

	ImGui::SetNextWindowSize({620.0f, 420.0f}, ImGuiCond_FirstUseEver);

	const bool focusWindow = focusRequested_;

	if (focusWindow) {
		ImGui::SetNextWindowCollapsed(false);
		ImGui::SetNextWindowFocus();
		focusRequested_ = false;
	}

	const bool windowVisible = ImGui::Begin("Scene Check", &open_);

	if (focusWindow && open_) {
		ui.FocusWindow("Scene Check");
	}

	if (!windowVisible) {
		ImGui::End();
		return {};
	}

	DrawCheckButton(ui, scene, fallback, bindings, editStateId);
	const auto requested = DrawIssues(ui, scene);
	ImGui::End();
	return requested;
}

void SceneCheckPanel::DrawCheckButton(const ImGuiSystem &ui, const Scene &scene,
                                      const CameraPose &fallback,
                                      std::span<const GameActionBinding> bindings,
                                      std::uint64_t editStateId) {
	const bool resultsOutdated =
	    checked_ && (checkedEditStateId_ != editStateId ||
	                 !std::ranges::equal(checkedBindings_, bindings));
	const bool checkClicked = ui.Button(resultsOutdated ? "Recheck Scene" : "Check Scene");
	if (resultsOutdated)
		ImGui::SetItemTooltip("Scene or input bindings changed.");
	if (checkClicked || checkRequested_) {
		checkRequested_ = false;

		try {
			std::vector<GameActionBinding> currentBindings(bindings.begin(), bindings.end());
			Check(scene, fallback, bindings);
			checkedBindings_.swap(currentBindings);
			checkedEditStateId_ = editStateId;
		} catch (const std::exception &error) {
			error_ = error.what();
		}
	}
}

SceneCheckPanel::Request SceneCheckPanel::DrawIssues(const ImGuiSystem &ui,
                                                    const Scene &scene) {
	if (!error_.empty()) {
		ImGui::TextWrapped("%s", error_.c_str());
	} else if (checked_ && issues_.empty()) {
		ui.Text("Last check found no issues.");
	}
	if (!assetActionError_.empty()) {
		ImGui::TextWrapped("%s", assetActionError_.c_str());
	}

	if (issues_.size() > 1 && ui.InputText("Search Issues", filter_)) {
		if (filter_.empty()) {
			scrollToIssue_ = lastIssue_;
		} else {
			lastIssue_.reset();
			scrollToIssue_.reset();
		}
	}

	const auto searchPath = PathUtils::FromPathSearch(filter_);
	bool hasMatches = false;
	Request requested;

	for (std::size_t i = 0; i < issues_.size(); ++i) {
		const auto &issue = issues_[i];

		if (!MatchesFilter(issue, scene, searchPath)) {
			continue;
		}
		hasMatches = true;

		DrawIssueRow(ui, scene, i, requested);
	}

	if (!issues_.empty() && !hasMatches) {
		ui.Text("No issues match the search.");
	}

	return requested;
}

void SceneCheckPanel::DrawIssueRow(const ImGuiSystem &ui, const Scene &scene,
                                   std::size_t i, Request &requested) {
	const auto &issue = issues_[i];
	ImGui::PushID(static_cast<int>(i));
	ImGui::Separator();
	ImGui::TextWrapped("%s", issue.message.c_str());
	if (scrollToIssue_ == i) {
		ImGui::SetScrollHereY(0.45f);
		scrollToIssue_.reset();
	}

	const auto *object = issue.objectId != 0 ? scene.FindObject(issue.objectId) : nullptr;
	const bool canSelectObject = object != nullptr;
	if (canSelectObject && ui.Button("Select Object")) {
		lastIssue_ = i;
		requested = Request{.objectId = issue.objectId};
	}

	if (!issue.assetPath.empty())
		DrawAssetActions(ui, object, i, requested);

	ImGui::PopID();
}

namespace {
bool IsValidAssetPath(const std::filesystem::path &reference) {
	return !reference.empty() &&
	       (!reference.has_root_path() || reference.is_absolute()) &&
	       reference.native().find(L'\0') == std::wstring::npos;
}

template <class Matches>
bool IsReferencedTexture(const std::filesystem::path &path, const SceneObject &object,
                         const Matches &matches) {
	return
	    PathUtils::IsImageFile(path) &&
	    ((object.image && matches(object.image->texture)) ||
	     (object.particleEmitter && matches(object.particleEmitter->texture)) ||
	     (object.meshRenderer &&
	      std::ranges::any_of(object.meshRenderer->textures.slots,
	                          [&](const auto &slot) { return matches(slot.second); })));
}

bool IsModelDependency(const SceneValidationIssue &issue, const SceneObject &object) {
	std::error_code status;
	return
	    object.HasMesh() &&
	    IsValidAssetPath(issue.modelPath) && IsValidAssetPath(object.mesh->modelPath) &&
	    PathUtils::IsSameFile(issue.modelPath, object.mesh->modelPath) &&
	    std::filesystem::is_regular_file(
	        PathUtils::ResolveFromExecutable(issue.modelPath), status);
}

bool AssetExists(const std::filesystem::path &path) {
	std::error_code status;
	return std::filesystem::is_regular_file(
	    IsValidAssetPath(path) ? PathUtils::ResolveFromExecutable(path)
	                               : path,
	    status);
}

bool DrawAssetButton(const ImGuiSystem &ui, const std::filesystem::path &path,
                     const char *label, bool hasObject, bool canOpen) {
	if (hasObject) {
		ImGui::SetItemTooltip("Right-click for asset actions.");
		return false;
	}
	if (canOpen && AssetExists(path)) {
		const bool clicked = ui.Button(label);
		ImGui::SetItemTooltip("Right-click to show the asset in Explorer.");
		return clicked;
	}
	if (ImGui::BeginItemTooltip()) {
		ImGui::TextUnformatted("Right-click to show the asset in Explorer.");
		ImGui::TextUnformatted(PathUtils::ToUtf8(path).c_str());
		ImGui::EndTooltip();
	}
	return false;
}
} // namespace

void SceneCheckPanel::DrawReloadAction(const ImGuiSystem &ui, const SceneObject &object,
                                       std::size_t i, bool fileExists, Request &requested) {
	const auto &issue = issues_[i];
	const auto matchesAsset = [&](const std::filesystem::path &reference) {
		return IsValidAssetPath(reference) && PathUtils::IsSameFile(issue.assetPath, reference);
	};
	// モデル本体の診断と依存ファイルの診断で、再読み込みするパスを分ける。
	const bool isReferencedModel =
	    object.HasMesh() && PathUtils::IsModelFile(issue.assetPath) &&
	    matchesAsset(object.mesh->modelPath);
	const bool isReferencedTexture =
	    IsReferencedTexture(issue.assetPath, object, matchesAsset);
	const bool modelDependency =
	    fileExists && !isReferencedModel && IsModelDependency(issue, object);
	const bool reloadModel = isReferencedModel || modelDependency;
	if ((reloadModel || isReferencedTexture) && fileExists &&
	    ui.MenuItem(reloadModel ? "Reload Model" : "Reload Texture")) {
		lastIssue_ = i;
		requested = Request{.reloadPath = modelDependency ? issue.modelPath : issue.assetPath};
	}
}

void SceneCheckPanel::DrawAssetActions(const ImGuiSystem &ui, const SceneObject *object,
                                       std::size_t i, Request &requested) {
	const auto &issue = issues_[i];
	const bool script = PathUtils::HasExtension(issue.assetPath, ".lua");
	const bool sceneFile = PathUtils::HasTypedJsonExtension(issue.assetPath, ".scene");
	const char *openLabel = script ? "Edit Script"
	                        : issue.destinationObjectId != 0 ? "Show Destination Object"
	                                                        : "Open Referenced Scene";
	const bool canOpen = script || sceneFile;
	bool openAsset = DrawAssetButton(ui, issue.assetPath, openLabel, object != nullptr, canOpen);
	bool revealAsset = false;
	ImGui::OpenPopupOnItemClick("SceneIssueAssetOptions");
	if (ImGui::BeginPopup("SceneIssueAssetOptions")) {
		revealAsset = ui.MenuItem("Show in Explorer");
		if (ImGui::BeginItemTooltip()) {
			ImGui::TextUnformatted(PathUtils::ToUtf8(issue.assetPath).c_str());
			ImGui::EndTooltip();
		}
		if (object) {
			const bool fileExists = AssetExists(issue.assetPath);
			if (fileExists && canOpen)
				openAsset = ui.MenuItem(openLabel);
			DrawReloadAction(ui, *object, i, fileExists, requested);
		}
		ImGui::EndPopup();
	}
	if (revealAsset) {
		lastIssue_ = i;
		ShellUtils::RevealLocationInExplorer(issue.assetPath, assetActionError_);
	}
	if (openAsset) {
		lastIssue_ = i;
		if (script) {
			requested = Request{.scriptPath = issue.assetPath,
			                    .scriptDiagnostic = issue.message};
		} else {
			requested = Request{.scenePath = issue.assetPath,
			                    .destinationObjectId = issue.destinationObjectId};
		}
	}
}
