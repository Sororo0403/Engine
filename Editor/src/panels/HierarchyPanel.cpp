#include "panels/HierarchyPanel.h"
#include "scene/SceneActivity.h"

#include "graphics/ui/ImGuiSystem.h"
#include "scene/Scene.h"
#include "selection/EditorSelection.h"

#include <imgui.h>
#include <imgui_stdlib.h>

#include <algorithm>
#include <format>
#include <map>
#include <utility>
#include <vector>

void HierarchyPanel::RequestReveal(SceneObjectId objectId) {
	scrollToId_ = objectId;
	revealRequested_ = objectId != 0;
}

void HierarchyPanel::DrawFilters(const Scene &scene) {
	ImGui::Checkbox("Hidden only", &filter_.hiddenOnly);
	using Component = HierarchyFilter::Component;
	struct ComponentOption {
		Component component;
		const char *label{};
	};
	constexpr ComponentOption options[] = {
	    {Component::ALL, "All objects"},
	    {Component::ANIMATION_PLAYER, "Animation Player"},
	    {Component::ANIMATOR, "Animator"},
	    {Component::AUDIO_LISTENER, "Audio Listener"},
	    {Component::AUDIO_SOURCE, "Audio Source"},
	    {Component::CAMERA, "Camera"},
	    {Component::CANVAS, "Canvas"},
	    {Component::CHARACTER, "Character Controller"},
	    {Component::COLLIDER, "Collider"},
	    {Component::COLOR_TINT, "Color Tint"},
	    {Component::DIRECTIONAL_LIGHT, "Directional Light"},
	    {Component::FOLLOW_CAMERA, "Follow Camera"},
	    {Component::LUA_SCRIPT, "Lua Script"},
	    {Component::MESH, "Mesh"},
	    {Component::MESH_RENDERER, "Mesh Renderer"},
	    {Component::MOTION_PATH, "Motion Path"},
	    {Component::PARTICLE_EMITTER, "Particle Emitter"},
	    {Component::POINT_LIGHT, "Point Light"},
	    {Component::PREFAB_INSTANCE, "Prefab Instance"},
	    {Component::RECT_TRANSFORM, "Rect Transform"},
	    {Component::RESPAWN, "Respawn"},
	    {Component::RIGID_BODY, "Rigid Body"},
	    {Component::SPOT_LIGHT, "Spot Light"},
	    {Component::TRANSFORM_ANIMATION, "Transform Animation"},
	    {Component::TRIGGER_ACTIONS, "Trigger Actions"},
	    {Component::UI_BUTTON, "UI Button"},
	    {Component::UI_IMAGE, "UI Image"},
	    {Component::UI_TEXT, "UI Text"},
	};
	const auto current = std::ranges::find(options, filter_.component,
	                                       &ComponentOption::component);
	const char *componentLabel =
	    current == std::ranges::end(options) ? options[0].label : current->label;

	ImGui::SetNextItemWidth(185.f);
	if (ImGui::BeginCombo("Component", componentLabel, ImGuiComboFlags_HeightLarge)) {
		for (const auto &option : options) {
			const bool selected = option.component == filter_.component;
			if (!selected && option.component != Component::ALL) {
				HierarchyFilter::Prepared componentFilter;
				componentFilter.component = option.component;
				if (!std::ranges::any_of(scene.GetObjects(), [&](const auto &entry) {
					    return componentFilter.Matches(entry.first, entry.second);
				    })) {
					continue;
				}
			}
			if (ImGui::Selectable(option.label, selected)) {
				filter_.component = option.component;
			}
			if (selected) {
				ImGui::SetItemDefaultFocus();
			}
		}
		ImGui::EndCombo();
	}
}

void HierarchyPanel::DrawToolbar(const ImGuiSystem &ui, const Scene &scene,
                                   const EditorSelection &selection, bool editable,
                                   Result &result) {
	if (editable) {
		if (ui.Button("+ Empty"))
			result.action = Action::CREATE_EMPTY;
		ImGui::SetItemTooltip("Create Empty");
		ui.SameLine();
	}

	const bool filtersActive = filter_.hiddenOnly ||
	                           filter_.component != HierarchyFilter::Component::ALL;
	if (ui.Button(filtersActive ? "Options*###HierarchyOptionsButton"
	                            : "Options###HierarchyOptionsButton"))
		ImGui::OpenPopup("HierarchyOptions");
	ImGui::SetItemTooltip("%zu selected. Filters.",
	                      selection.GetCount());
	if (ImGui::GetContentRegionAvail().x >= 240.f)
		ui.SameLine();
	ImGui::SetNextItemWidth(-1.f);
	ImGui::InputTextWithHint("##HierarchySearch", "Search", &filter_.text);
	ImGui::SetItemTooltip(
	    "Search by name, tag:Player for an exact tag, or id:42 for an exact ID.");

	if (ImGui::BeginPopup("HierarchyOptions")) {
		DrawFilters(scene);

		ImGui::EndPopup();
	}
}

void HierarchyPanel::AcceptParent(SceneObjectId parent, bool editable, Result &result) {
	if (!editable || !ImGui::BeginDragDropTarget())
		return;
	if (const auto *payload =
	        ImGui::AcceptDragDropPayload("EDITOR_HIERARCHY_OBJECTS")) {
		if (payload->Data && payload->DataSize > 0 &&
		    payload->DataSize % sizeof(SceneObjectId) == 0) {
			const auto *ids =
			    static_cast<const SceneObjectId *>(payload->Data);
			result.parentObjects.assign(
			    ids, ids + payload->DataSize / sizeof(SceneObjectId));
			result.parentId = parent;
			result.keepWorld = !ImGui::GetIO().KeyAlt;
			result.action = Action::REPARENT_OBJECTS;
		}
	}

	ImGui::EndDragDropTarget();
}

HierarchyPanel::SelectionMenuState HierarchyPanel::GetSelectionMenuState(
    const Scene &scene, const EditorSelection &selection) const {
	SelectionMenuState state;

	for (const auto selectedId : selection.GetIds()) {
		const bool disabled =
		    IsScenePickingDisabled(selectedId);
		state.canDisablePicking |= !disabled;
		state.canEnablePicking |= disabled;
		if (const auto *selected = scene.FindObject(selectedId)) {
			const bool hidden = selected->IsHidden();
			state.canHide |= selected->meshRenderer && !hidden;
			state.canShow |= hidden;
		}
		if (state.canDisablePicking && state.canEnablePicking && state.canHide && state.canShow)
			break;
	}
	return state;
}

HierarchyPanel::SelectionMenuState HierarchyPanel::DrawPickingOptions(
    const ImGuiSystem &ui, const Scene &scene, EditorSelection &selection, Result &result) {
	auto state = GetSelectionMenuState(scene, selection);

	if (state.canDisablePicking &&
	    ui.MenuItem("Disable Scene Picking") &&
	    SetScenePickingDisabled(scene, selection.GetIds(), true)) {
		result.selectionChanged |= selection.Clear();
		state.canHide = state.canShow = false;
		rangeAnchorId_ = 0;
		scrollToId_ = 0;
	}

	if (state.canEnablePicking &&
	    ui.MenuItem("Enable Scene Picking")) {
		SetScenePickingDisabled(scene, selection.GetIds(), false);
	}
	return state;
}

void HierarchyPanel::DrawRowMenu(const ImGuiSystem &ui, const Scene &scene, SceneObjectId id,
                                   EditorSelection &selection, bool editable, Result &result) {
	if (editable && ImGui::BeginPopupContextItem()) {
		// 選択済みの項目ではグループを保ち、未選択の項目だけ選び直す
		if (!selection.Contains(id)) {
			result.selectionChanged |= selection.SelectOnly(id);
			rangeAnchorId_ = id;
			scrollToId_ = 0;
		}

		if (ui.MenuItem("Copy", "Ctrl+C")) {
			result.action = Action::COPY_OBJECTS;
		}

		const auto menu = DrawPickingOptions(ui, scene, selection, result);

		if (selection.GetCount() == 1 && ui.MenuItem("Rename", "F2")) {
			result.action = Action::RENAME_OBJECT;
		}

		if (ui.MenuItem("Duplicate", "Ctrl+D", true)) {
			result.action = Action::DUPLICATE_OBJECTS;
		}

		if (menu.canHide && ui.MenuItem("Hide Selected")) {
			result.action = Action::HIDE_OBJECTS;
		}

		if (menu.canShow && ui.MenuItem("Show Selected")) {
			result.action = Action::SHOW_OBJECTS;
		}

		ui.Separator();

		if (ui.MenuItem("Delete", "Delete", true)) {
			result.action = Action::DELETE_OBJECTS;
		}
		ImGui::EndPopup();
	}
}

void HierarchyPanel::ScrollToRow(SceneObjectId id) {
	// マウス操作中の一覧を動かさず、表示対象の位置へスクロールする
	if (scrollToId_ == id && !ImGui::IsAnyItemActive() &&
	    !ImGui::IsMouseDown(ImGuiMouseButton_Left) &&
	    !ImGui::IsMouseDown(ImGuiMouseButton_Right) &&
	    !ImGui::IsMouseDown(ImGuiMouseButton_Middle)) {
		ImGui::SetScrollHereY(0.5f);
		scrollToId_ = 0;
	}
}

void HierarchyPanel::HandleRowSelection(SceneObjectId id, const SceneObject &object,
                                        std::span<const SceneObjectId> visibleIds,
                                        SceneObjectId keyboardFocusId,
                                        EditorSelection &selection, Result &result) {
	const auto &io = ImGui::GetIO();
	if (ImGui::IsItemClicked(ImGuiMouseButton_Left) &&
	    !ImGui::IsItemToggledOpen()) {
		const bool changed = SelectObject(id, visibleIds, io.KeyCtrl,
		                                  io.KeyShift, selection);
		scrollToId_ = 0;

		if (changed) {
			result.selectionChanged = true;
		}
	}

	if (keyboardFocusId == id) {
		ImGui::SetKeyboardFocusHere(-1);
	}

	ScrollToRow(id);

	if ((!object.IsHidden() || !object.HasMesh()) &&
	    ImGui::IsItemHovered() &&
	    ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
	    !io.KeyCtrl && !io.KeyShift && !io.KeyAlt) {
		result.selectionChanged |=
		    SelectObject(id, visibleIds, false, false, selection);
		result.action = Action::FRAME_SELECTED;
		scrollToId_ = 0;
	}
}

static void DrawDragSource(const ImGuiSystem &ui, SceneObjectId id, std::string_view name,
                           const EditorSelection &selection, bool editable) {
	if (editable && ImGui::BeginDragDropSource()) {
		const auto draggedIds = selection.Contains(id)
		    ? selection.GetIds()
		    : std::span<const SceneObjectId>{&id, 1};
		ImGui::SetDragDropPayload("EDITOR_HIERARCHY_OBJECTS", draggedIds.data(),
		                          draggedIds.size_bytes(), ImGuiCond_Once);

		ui.Text(name);
		ui.Text(ImGui::GetIO().KeyAlt
		            ? "Keep Local Transform"
		            : "Keep World Transform (Alt: Keep Local)");
		ImGui::EndDragDropSource();
	}
}

static float GetRowIndent(const Scene &scene, const SceneObject &object,
                          const auto *rowState, bool filtered) {
	float indent = 0;

	if (rowState) {
		indent = static_cast<float>(rowState->depth) * ImGui::GetStyle().IndentSpacing;
	} else if (!filtered) {
		auto parent = object.GetParentId();
		for (std::size_t depth = 0;
		     parent != 0 && depth < scene.GetObjects().size(); ++depth) {
			const auto *ancestor = scene.FindObject(parent);
			if (!ancestor)
				break;
			indent += ImGui::GetStyle().IndentSpacing;
			parent = ancestor->GetParentId();
		}
	}
	return indent;
}

std::string HierarchyPanel::MakeRowLabel(SceneObjectId id, const SceneObject &object,
                                         std::string_view name, bool active,
                                         const EditorSelection &selection) const {
	// アクティブ物体に印を付けても、項目のIDは変えない
	return std::format(
	    "{}{}{}{}{}###SceneObject{}",
	    selection.GetCount() > 1 && selection.GetActiveId() == id ? "> " : "",
	    !active
	        ? (object.active ? "[Inactive Parent] " : "[Inactive] ")
	        : "",
	    !object.IsHidden() ? "" : "[Hidden] ",
	    IsScenePickingDisabled(id)
	        ? "[No Scene Pick] "
	        : "",
	    name, id);
}

void HierarchyPanel::DrawRowNode(const std::string &label, SceneObjectId id, bool branch,
                                 const EditorSelection &selection) {
	auto flags = ImGuiTreeNodeFlags_NoTreePushOnOpen |
	             ImGuiTreeNodeFlags_SpanAvailWidth |
	             ImGuiTreeNodeFlags_OpenOnArrow;
	if (!branch)
		flags |= ImGuiTreeNodeFlags_Leaf;
	if (selection.Contains(id))
		flags |= ImGuiTreeNodeFlags_Selected;
	if (branch) {
		ImGui::SetNextItemOpen(!collapsed_.contains(id), ImGuiCond_Always);
	}
	const bool open = ImGui::TreeNodeEx(label.c_str(), flags);

	if (branch && ImGui::IsItemToggledOpen()) {
		if (open)
			collapsed_.erase(id);
		else
			collapsed_.insert(id);
	}
}

void HierarchyPanel::DrawObjectRow(
    const ImGuiSystem &ui, const Scene &scene, SceneObjectId id, const RowState *rowState,
    bool filtered, bool hasChildren, std::span<const SceneObjectId> visibleIds,
    SceneObjectId keyboardFocusId, EditorSelection &selection, bool editable, Result &result) {
	const SceneObject &object = rowState ? *rowState->object : scene.GetObjects().at(id);
	const std::string_view name = object.name.empty()
	                                  ? std::string_view{"Object"}
	                                  : std::string_view{object.name};

	const bool active = rowState ? rowState->active : SceneActivity::IsActive(scene, id);

	const auto label = MakeRowLabel(id, object, name, active, selection);

	const float indent = GetRowIndent(scene, object, rowState, filtered);

	if (indent > 0)
		ImGui::Indent(indent);
	DrawRowNode(label, id, !filtered && hasChildren, selection);

	HandleRowSelection(id, object, visibleIds, keyboardFocusId, selection, result);

	DrawDragSource(ui, id, name, selection, editable);

	AcceptParent(id, editable, result);

	DrawRowMenu(ui, scene, id, selection, editable, result);

	if (indent > 0)
		ImGui::Unindent(indent);
}

void HierarchyPanel::DrawObjects(const ImGuiSystem &ui, const Scene &scene,
                                 EditorSelection &selection, bool editable, Result &result) {
	const bool drawObjects = ui.BeginChild("HierarchyObjects", 0.0f, 0.0f);

	if (drawObjects) {
		std::set<SceneObjectId> hasChildren;
		std::vector<RowState> rows;
		const auto visibleIds = GetVisibleIds(scene, &hasChildren, &rows);
		const auto &objects = scene.GetObjects();


		ui.Selectable("Scene Root###HierarchyRoot", false);
		AcceptParent(0, editable, result);
		const bool filtered = IsFiltered();
		// 描画と範囲選択で同じ表示一覧を使用し、検索で隠れた項目を除く
		SceneObjectId keyboardFocusId = 0;
		result.selectionChanged |=
		    NavigateSelection(visibleIds, selection, keyboardFocusId);

		for (std::size_t row = 0; row < visibleIds.size(); ++row) {
			const auto id = visibleIds[row];
			const auto *rowState = rows.empty() ? nullptr : &rows[row];
			DrawObjectRow(ui, scene, id, rowState, filtered, hasChildren.contains(id),
			              visibleIds, keyboardFocusId, selection, editable, result);
		}

		if (visibleIds.empty()) {
			ui.Text(objects.empty() ? "No objects." : "No matching objects.");
		}

	}

	ui.EndChild();
}

HierarchyPanel::Result
HierarchyPanel::Draw(const ImGuiSystem &ui, const Scene &scene,
                     EditorSelection &selection, bool editable) {
	Result result;

	// 検索で隠れた物体は残し、削除済みの物体だけ取り除く
	result.selectionChanged = selection.RemoveMissing(scene);

	// Sceneビューや複製など、Hierarchy以外で変わった選択も基準へ反映する
	const SceneObjectId activeId = selection.GetActiveId();

	if (activeId != lastActiveId_) {
		rangeAnchorId_ = activeId;

		if (!revealRequested_) {
			scrollToId_ = activeId;
		}
	}

	if (!scene.Contains(rangeAnchorId_)) {
		rangeAnchorId_ = 0;
	}

	lastActiveId_ = activeId;

	const auto *scrollObject = scene.FindObject(scrollToId_);
	if (!scrollObject) {
		scrollToId_ = 0;
		revealRequested_ = false;
	}

	const bool focusWindow = revealRequested_;

	if (focusWindow) {
		if (!filter_.Prepare().Matches(scrollToId_, *scrollObject))
			filter_.Clear();
		ImGui::SetNextWindowCollapsed(false);
		ImGui::SetNextWindowFocus();
	}

	const bool windowVisible = ui.BeginWindow("Hierarchy");

	if (focusWindow) {
		ui.FocusWindow("Hierarchy");
	}

	if (!windowVisible) {
		ui.EndWindow();
		return result;
	}

	revealRequested_ = false;

	DrawToolbar(ui, scene, selection, editable, result);
	// 外部から選ばれた子を表示するときは、祖先の折りたたみを解除する。
	if (scrollObject) {
		auto parent = scrollObject->GetParentId();
		for (std::size_t count = 0;
		     parent != 0 && count < scene.GetObjects().size(); ++count) {
			collapsed_.erase(parent);
			const auto *object = scene.FindObject(parent);
			if (!object)
				break;
			parent = object->GetParentId();
		}
	}

	DrawObjects(ui, scene, selection, editable, result);

	result.windowFocused =
	    ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows |
	                           ImGuiFocusedFlags_NoPopupHierarchy);

	ui.EndWindow();
	lastActiveId_ = selection.GetActiveId();
	return result;
}

void HierarchyPanel::OnSceneReloaded(const Scene &scene, SceneObjectId activeId) {
	const auto missing = [&](SceneObjectId id) { return !scene.Contains(id); };
	std::erase_if(collapsed_, missing);
	std::erase_if(scenePickingDisabled_, missing);
	rangeAnchorId_ = activeId;
	lastActiveId_ = activeId;
	scrollToId_ = activeId;
	revealRequested_ = false;
}

void HierarchyPanel::Clear() {
	filter_.Clear();
	collapsed_.clear();
	scenePickingDisabled_.clear();
	rangeAnchorId_ = 0;
	lastActiveId_ = 0;
	scrollToId_ = 0;
	revealRequested_ = false;
}

std::span<const SceneObjectId>
HierarchyPanel::GetScenePickingDisabledIds() const {
	return scenePickingDisabled_;
}

bool HierarchyPanel::SetScenePickingDisabled(const Scene &scene,
                                             std::span<const SceneObjectId> ids,
                                             bool disabled) {
	for (const auto id : ids) {
		if (id == 0 || !scene.Contains(id)) {
			return false;
		}
	}

	auto next = scenePickingDisabled_;

	for (const auto id : ids) {
		if (disabled) {
			if (std::find(next.begin(), next.end(), id) == next.end()) {
				next.push_back(id);
			}
		} else {
			std::erase(next, id);
		}
	}

	scenePickingDisabled_.swap(next);
	return true;
}

bool HierarchyPanel::IsScenePickingDisabled(SceneObjectId id) const {
	return std::ranges::find(scenePickingDisabled_, id) != scenePickingDisabled_.end();
}

namespace {

using ObjectEntry = std::map<SceneObjectId, SceneObject>::value_type;
using ChildIndex = std::map<SceneObjectId, std::vector<const ObjectEntry *>>;

ChildIndex IndexChildren(const Scene &scene, std::set<SceneObjectId> *hasChildren) {
	ChildIndex children;
	for (const auto &objectEntry : scene.GetObjects()) {
		const auto &object = objectEntry.second;
		const auto parent = object.GetParentId();
		const auto [entry, inserted] = children.try_emplace(parent);
		entry->second.push_back(&objectEntry);
		if (hasChildren && inserted && parent != 0) {
			hasChildren->insert(parent);
		}
	}
	return children;
}

} // namespace

std::size_t HierarchyPanel::CollectVisibleTreeRows(
    const Scene &scene, std::set<SceneObjectId> *hasChildren,
    std::vector<RowState> *rows, std::vector<SceneObjectId> &ids) const {
	auto children = IndexChildren(scene, hasChildren);

	struct PendingNode {
		const ObjectEntry *entry;
		bool visible;
		std::size_t depth;
		bool parentActive;
	};
	std::vector<PendingNode> stack;
	const auto &roots = children[0];
	for (auto root = roots.rbegin(); root != roots.rend(); ++root)
		stack.push_back({*root, true, 0, true});

	std::size_t visited = 0;

	while (!stack.empty()) {
		const auto [entry, visible, depth, parentActive] = stack.back();
		stack.pop_back();
		++visited;
		const auto &[id, object] = *entry;
		const bool active = rows && visible && parentActive && object.active;
		if (visible) {
			ids.push_back(id);
			if (rows)
				rows->push_back({&object, depth, active});
		}

		if (const auto found = children.find(id); found != children.end()) {
			const auto &descendants = found->second;
			const bool childrenVisible = visible && !collapsed_.contains(id);
			for (auto child = descendants.rbegin(); child != descendants.rend(); ++child)
				stack.push_back({*child, childrenVisible, depth + 1, active});
		}
	}
	return visited;
}

std::vector<SceneObjectId>
HierarchyPanel::GetVisibleIds(const Scene &scene,
                              std::set<SceneObjectId> *hasChildren,
                              std::vector<RowState> *rows) const {
	if (rows) {
		rows->clear();
	}
	if (hasChildren) {
		hasChildren->clear();
	}
	std::vector<SceneObjectId> ids;
	ids.reserve(scene.GetObjects().size());

	if (IsFiltered()) {
		const auto filter = filter_.Prepare();
		for (const auto &[id, object] : scene.GetObjects()) {
			if (filter.Matches(id, object)) {
				ids.push_back(id);
			}
		}
		return ids;
	}

	const auto visited = CollectVisibleTreeRows(scene, hasChildren, rows, ids);

	// 各物体は親を一つだけ持つため、ルートから届かない項目は親の欠損か循環を示す。
	if (visited != scene.GetObjects().size()) {
		if (rows)
			rows->clear();
		ids.clear();
		for (const auto &[id, object] : scene.GetObjects()) {
			ids.push_back(id);
		}
	}
	return ids;
}

bool HierarchyPanel::IsFiltered() const {
	return !filter_.text.empty() || filter_.hiddenOnly ||
	       filter_.component != HierarchyFilter::Component::ALL;
}

bool HierarchyPanel::SelectAllVisible(const Scene &scene,
                                      EditorSelection &selection) {
	auto ids = GetVisibleIds(scene);
	const auto current = selection.GetIds();

	if (std::equal(current.begin(), current.end(), ids.begin(), ids.end())) {
		return false;
	}

	rangeAnchorId_ = ids.empty() ? 0 : ids.front();
	const bool changed = selection.Set(std::move(ids));
	lastActiveId_ = selection.GetActiveId();
	return changed;
}

namespace {

bool CanNavigateHierarchy() {
	const auto &io = ImGui::GetIO();

	if (io.AppFocusLost || io.WantTextInput || io.KeyAlt ||
	    ImGui::IsAnyItemActive() ||
	    (ImGui::GetItemFlags() & ImGuiItemFlags_Disabled) != 0 ||
	    !ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows |
	                            ImGuiFocusedFlags_NoPopupHierarchy) ||
	    ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) {
		return false;
	}

	const auto buttons = {ImGuiMouseButton_Left, ImGuiMouseButton_Right,
	                      ImGuiMouseButton_Middle};
	if (std::ranges::any_of(buttons, [](auto button) {
	        return ImGui::IsMouseDown(button) || ImGui::IsMouseReleased(button);
	    })) {
		return false;
	}
	return true;
}

std::size_t GetNavigationIndex(std::span<const SceneObjectId> visibleIds,
                               SceneObjectId activeId, ImGuiKey pressed) {
	const auto active = std::find(visibleIds.begin(), visibleIds.end(),
	                              activeId);
	std::size_t index = 0;

	if (pressed == ImGuiKey_End ||
	    (active == visibleIds.end() && pressed == ImGuiKey_UpArrow)) {
		index = visibleIds.size() - 1;
	} else if (pressed != ImGuiKey_Home && active != visibleIds.end()) {
		index = static_cast<std::size_t>(active - visibleIds.begin());

		if (pressed == ImGuiKey_UpArrow && index > 0) {
			--index;
		} else if (pressed == ImGuiKey_DownArrow &&
		           index + 1 < visibleIds.size()) {
			++index;
		}
	}
	return index;
}

} // namespace

bool HierarchyPanel::NavigateSelection(
    std::span<const SceneObjectId> visibleIds, EditorSelection &selection,
    SceneObjectId &focusId) {
	focusId = 0;
	if (!CanNavigateHierarchy())
		return false;

	ImGuiKey pressed = ImGuiKey_None;
	bool control = false;
	bool shift = false;
	const auto flags =
	    ImGuiInputFlags_Repeat | ImGuiInputFlags_RouteFromRootWindow;

	for (const auto key :
	     {ImGuiKey_UpArrow, ImGuiKey_DownArrow, ImGuiKey_Home, ImGuiKey_End}) {
		// 修飾キーを同時に押した最初のフレームにも届くよう、全ての組み合わせを登録する
		const bool plain = ImGui::Shortcut(key, flags);
		const bool range = ImGui::Shortcut(ImGuiMod_Shift | key, flags);
		const bool addRange =
		    ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiMod_Shift | key, flags);

		if (pressed == ImGuiKey_None && (plain || range || addRange)) {
			pressed = key;
			control = addRange;
			shift = range || addRange;
		}
	}

	if (pressed == ImGuiKey_None || visibleIds.empty()) {
		return false;
	}

	const auto index = GetNavigationIndex(visibleIds, selection.GetActiveId(), pressed);

	focusId = visibleIds[index];
	scrollToId_ = focusId;
	return SelectObject(focusId, visibleIds, control, shift, selection);
}

bool HierarchyPanel::SelectObject(SceneObjectId objectId,
                                  std::span<const SceneObjectId> visibleIds,
                                  bool control, bool shift,
                                  EditorSelection &selection) {
	if (!shift) {
		rangeAnchorId_ = objectId;
		return control ? selection.Toggle(objectId)
		               : selection.SelectOnly(objectId);
	}

	const auto clicked =
	    std::find(visibleIds.begin(), visibleIds.end(), objectId);

	if (clicked == visibleIds.end()) {
		return false;
	}

	auto anchor =
	    std::find(visibleIds.begin(), visibleIds.end(), rangeAnchorId_);

	if (anchor == visibleIds.end()) {
		// 基準が非表示、未指定、または削除済みならクリック先から開始する
		anchor = clicked;
		rangeAnchorId_ = objectId;
	}

	const auto [first, last] = std::minmax(anchor, clicked);

	std::vector<SceneObjectId> ids;

	if (control) {
		const auto current = selection.GetIds();
		ids.assign(current.begin(), current.end());
	}

	// クリック先は末尾に置き、逆方向の範囲選択でもアクティブにする
	std::erase(ids, objectId);

	for (auto it = first; it != last + 1; ++it) {
		if (*it != objectId &&
		    std::find(ids.begin(), ids.end(), *it) == ids.end()) {
			ids.push_back(*it);
		}
	}

	ids.push_back(objectId);

	const auto current = selection.GetIds();

	if (std::equal(current.begin(), current.end(), ids.begin(), ids.end())) {
		return false;
	}

	return selection.Set(std::move(ids));
}
