#include "gameplay/ScriptInspector.h"
#include "assets/AssetDragDrop.h"
#include "graphics/ui/ImGuiSystem.h"
#include "history/EditorHistory.h"
#include "platform/windows/PathUtils.h"
#include "scene/Scene.h"
#include "scripting/LuaScript.h"
#include <algorithm>
#include <format>
#include <imgui.h>
#include <imgui_stdlib.h>

void ScriptInspector::Clear() {
	draftObject_ = 0;
	initial_.clear();
	draft_.clear();
	initialStateError_.clear();
	referenceName_ = "target";
	prefabName_ = "prefab";
	sceneName_ = "scene";
	error_.clear();
	edit_.clear();
}

namespace {
template <class Save>
void DrawAssetPicker(const ImGuiSystem &ui, const char *label, std::filesystem::path &path,
                     std::span<const std::filesystem::path> candidates,
                     AssetDragDrop::Kind kind, const Save &save) {
	const auto preview = path.empty() ? std::string("None")
	                                  : PathUtils::ToUtf8(path.filename());
	if (ImGui::BeginCombo(label, preview.c_str())) {
		if (ui.Selectable("None", path.empty()) && !path.empty()) {
			path.clear();
			save();
		}
		for (const auto &candidate : candidates) {
			const auto title = PathUtils::ToUtf8(candidate);
			if (ui.Selectable(title.c_str(), path == candidate) && path != candidate) {
				path = candidate;
				save();
			}
		}
		ImGui::EndCombo();
	}
	if (auto dropped = AssetDragDrop::AcceptTarget(kind);
	    !dropped.empty() && dropped != path) {
		path = std::move(dropped);
		save();
	}
}

template <class Slots>
bool DrawAssetSlots(const ImGuiSystem &ui, SceneObjectId id, ScriptComponent &value,
                    EditorHistory &history, Slots &slots,
                    std::span<const std::filesystem::path> candidates,
                    AssetDragDrop::Kind kind, const char *labelPrefix,
                    const char *tooltip, const char *popup, const char *removeLabel) {
	bool changed = false;
	const auto save = [&] { changed |= history.SetScript(id, value); };
	std::size_t removed = slots.size();
	for (std::size_t i = 0; i < slots.size(); ++i) {
		ImGui::PushID(static_cast<int>(i));
		auto &[name, path] = slots[i];
		const auto label = labelPrefix + name;
		if (path.empty() && candidates.empty())
			ui.Text(label);
		else
			DrawAssetPicker(ui, label.c_str(), path, candidates, kind, save);
		ImGui::SetItemTooltip("%s", tooltip);
		if (ImGui::BeginPopupContextItem(popup)) {
			if (ui.MenuItem(removeLabel))
				removed = i;
			ImGui::EndPopup();
		}
		ImGui::PopID();
	}
	if (removed < slots.size()) {
		slots.erase(slots.begin() + static_cast<std::ptrdiff_t>(removed));
		changed |= history.SetScript(id, value);
	}
	return changed;
}

bool DrawObjectReferences(const ImGuiSystem &ui, const Scene &scene,
                          SceneObjectId id, ScriptComponent &value, EditorHistory &history) {
	bool changed = false;
	std::size_t remove = value.references.size();

	for (std::size_t i = 0; i < value.references.size(); ++i) {
		ImGui::PushID(static_cast<int>(i));
		auto &[name, target] = value.references[i];
		const auto *selected = scene.FindObject(target);
		const auto label =
		    selected ? std::format("{} (ID {})", selected->name, target)
		    : target ? std::format("Missing (ID {})", target)
		             : "None";
		if (ImGui::BeginCombo(name.c_str(), label.c_str())) {
			if (ui.Selectable("None", target == 0) && target != 0) {
				target = 0;
				changed |= history.SetScript(id, value);
			}

			for (const auto &[other, entry] : scene.GetObjects()) {
				const auto item = std::format("{} (ID {})", entry.name, other);

				if (ui.Selectable(item.c_str(), target == other) && target != other) {
					target = other;
					changed |= history.SetScript(id, value);
				}
			}

			ImGui::EndCombo();
		}

		ImGui::SetItemTooltip("Right-click to remove this object reference.");
		if (ImGui::BeginPopupContextItem("ObjectReferenceActions")) {
			if (ui.MenuItem("Remove Reference"))
				remove = i;
			ImGui::EndPopup();
		}
		ImGui::PopID();
	}

	if (remove < value.references.size()) {
		value.references.erase(value.references.begin() +
		                       static_cast<std::ptrdiff_t>(remove));
		changed |= history.SetScript(id, value);
	}
	return changed;
}

} // namespace

bool ScriptInspector::DrawScriptAsset(
    const ImGuiSystem &ui, SceneObjectId id, ScriptComponent &value, EditorHistory &history,
    std::span<const std::filesystem::path> scripts) {
	bool changed = false;
	if (ui.Checkbox("Script Enabled", value.enabled))
		changed |= history.SetScript(id, value);
	if (!value.asset.empty() || !scripts.empty()) {
		DrawAssetPicker(ui, "Script Asset", value.asset, scripts, AssetDragDrop::Kind::SCRIPT,
		                [&] { changed |= history.SetScript(id, value); });
	}
	if (!value.asset.empty() && ui.Button("Edit Script"))
		edit_ = value.asset;
	return changed;
}

bool ScriptInspector::DrawInitialState(const ImGuiSystem &ui, SceneObjectId id,
                                       const SceneObject &object, ScriptComponent &value,
                                       EditorHistory &history) {
	bool changed = false;
	if (ImGui::TreeNode("Initial State")) {
		if (ImGui::InputTextMultiline("##InitialStateJson", &draft_, {0, 100}))
			initialStateError_.clear();
		const bool hasInitialStateChanges = draft_ != initial_;
		ImGui::SetItemTooltip(hasInitialStateChanges
		    ? "Apply to record one undo step, or right-click to reload saved values."
		    : "JSON object used at Play / Restart.");
		if (hasInitialStateChanges && ImGui::BeginPopupContextItem("InitialStateActions")) {
			if (ui.MenuItem("Reload Initial State")) {
				initial_ = object.script->initialState;
				draft_ = initial_;
				initialStateError_.clear();
			}
			ImGui::EndPopup();
		}
		if (draft_ != initial_) {
			if (ui.Button("Apply Initial State")) {
				std::string normalized;

				if (LuaScript::NormalizeState(draft_, normalized, initialStateError_)) {
					value.initialState = std::move(normalized);
					changed |= history.SetScript(id, value);
					initial_ = value.initialState;
					draft_ = initial_;
				}
			}
		}
		if (!initialStateError_.empty())
			ImGui::TextWrapped("%s", initialStateError_.c_str());
		ImGui::TreePop();
	}
	return changed;
}

bool ScriptInspector::Draw(const ImGuiSystem &ui, const Scene &scene,
                           SceneObjectId id, SceneObject &object,
                           EditorHistory &history,
                           std::span<const std::filesystem::path> scripts,
                           std::span<const std::filesystem::path> prefabs,
                           std::span<const std::filesystem::path> scenes) {
	edit_.clear();
	if (!object.script)
		return false;
	if (draftObject_ != id || initial_ != object.script->initialState) {
		draftObject_ = id;
		initial_ = object.script->initialState;
		draft_ = initial_;
		initialStateError_.clear();
		error_.clear();
	}

	const bool open = ui.CollapsingHeader("Lua Script");
	ImGui::SetItemTooltip("Right-click for script component actions.");
	if (ImGui::BeginPopupContextItem("LuaScriptActions")) {
		const bool remove = ui.MenuItem("Remove Lua Script");
		ImGui::EndPopup();
		if (remove) {
			const bool changed = history.SetScript(id, std::nullopt);
			Clear();
			return changed;
		}
	}
	if (!open)
		return false;
	const auto scope = std::to_string(id);
	ImGui::PushID(scope.c_str());
	ImGui::PushID("ScriptInspector");
	auto value = *object.script;
	bool changed = false;
	changed |= DrawScriptAsset(ui, id, value, history, scripts);
	changed |= DrawInitialState(ui, id, object, value, history);

	changed |= DrawObjectReferences(ui, scene, id, value, history);

	const auto drawAddSlot = [&](const char *nameLabel, const char *addLabel,
	                             std::string &name, auto member, std::size_t maximum,
	                             const char *invalidName) {
		if ((value.*member).size() >= maximum)
			return;

		ui.InputText(nameLabel, name);
		if (!ui.Button(addLabel))
			return;

		auto next = value;
		auto &slots = next.*member;
		slots.emplace_back();
		slots.back().first = name;
		if (!next.IsValid()) {
			error_ = invalidName;
			return;
		}
		changed |= history.SetScript(id, next);
		error_.clear();
	};

	drawAddSlot("Reference Name", "Add Reference", referenceName_, &ScriptComponent::references,
	            ScriptComponent::kMaximumReferences,
	            "Use a unique, nonempty reference name of at most 64 bytes.");

	ImGui::PushID("PrefabSlots");
	changed |= DrawAssetSlots(ui, id, value, history, value.prefabs, prefabs, AssetDragDrop::Kind::PREFAB, "Prefab: ",
	               "Right-click to remove this prefab reference.", "PrefabReferenceActions",
	               "Remove Prefab");
	drawAddSlot("Prefab Name", "Add Prefab", prefabName_, &ScriptComponent::prefabs,
	            ScriptComponent::kMaximumPrefabs,
	            "Use a unique, nonempty Prefab name of at most 64 bytes.");
	ImGui::PopID();

	ImGui::PushID("SceneSlots");
	changed |= DrawAssetSlots(ui, id, value, history, value.scenes, scenes, AssetDragDrop::Kind::SCENE, "Scene: ",
	               "Right-click to remove this scene slot.", "SceneSlotActions", "Remove Scene");
	drawAddSlot("Scene Name", "Add Scene", sceneName_, &ScriptComponent::scenes,
	            ScriptComponent::kMaximumScenes,
	            "Use a unique, nonempty Scene name of at most 64 bytes.");
	ImGui::PopID();
	if (!error_.empty())
		ImGui::TextWrapped("%s", error_.c_str());

	ImGui::PopID();
	ImGui::PopID();
	return changed;
}

void ScriptInspector::DrawReadOnly(
    const ImGuiSystem &ui, const SceneObject &object,
    std::optional<std::string_view> state) const {
	if (!object.script || !ui.CollapsingHeader("Lua Script"))
		return;
	ui.Text(object.script->enabled ? "Enabled" : "Disabled");
	ui.Text(PathUtils::ToUtf8(object.script->asset));
	for (const auto &[name, target] : object.script->references)
		ui.Text(std::format("{}: ID {}", name, target));
	for (const auto &[name, path] : object.script->prefabs)
		ui.Text(std::format("Prefab {}: {}", name, PathUtils::ToUtf8(path)));
	for (const auto &[name, path] : object.script->scenes)
		ui.Text(std::format("Scene {}: {}", name, PathUtils::ToUtf8(path)));
	ui.Text("State");
	if (state)
		ImGui::TextWrapped("%.*s", static_cast<int>(state->size()),
		                   state->data());
	else
		ui.Text("Not initialized");
}
