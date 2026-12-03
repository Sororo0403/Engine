#include "panels/InspectorPanel.h"
#include "animation/AnimatorInspector.h"
#include "animation/AnimationClipAsset.h"
#include "animation/TransformAnimationInspector.h"
#include "appearance/ColorTintInspector.h"
#include "appearance/TextureSlotInspector.h"
#include "gameplay/MotionPathInspector.h"
#include "lighting/PointLightInspector.h"
#include "lighting/SpotLightInspector.h"
#include "particles/ParticleEmitterInspector.h"
#include "physics/RigidBodyInspector.h"
#include "scene/SceneActivity.h"
#include "ui/UIInspector.h"

#include "assets/AssetDatabase.h"
#include "assets/AssetDragDrop.h"
#include "camera/CameraInspector.h"
#include "gameplay/GameplayInspector.h"
#include "gameplay/TriggerActionsInspector.h"
#include "graphics/model/ModelManager.h"
#include "graphics/ui/ImGuiSystem.h"
#include "history/EditorHistory.h"
#include "math/TransformUtils.h"
#include "physics/ColliderInspector.h"
#include "platform/windows/PathUtils.h"
#include "scene/Scene.h"

#include <imgui.h>

#include <DirectXMath.h>
#include <algorithm>
#include <cctype>
#include <format>
#include <map>
#include <string>
#include <string_view>
#include <utility>

namespace {

void DrawDirectionalShadows(ShadowSettings &shadows) {
	ImGui::SeparatorText("Directional Shadows");
	ImGui::Checkbox("Enable Shadows", &shadows.enabled);
	if (!shadows.enabled) {
		return;
	}
	const auto resolution = std::to_string(shadows.resolution);

	if (ImGui::BeginCombo("Shadow Resolution", resolution.c_str())) {
		for (int size : ShadowSettings::kResolutions) {
			const auto label = std::to_string(size);
			if (ImGui::Selectable(label.c_str(),
			                      shadows.resolution == size))
				shadows.resolution = size;
		}

		ImGui::EndCombo();
	}

	ImGui::DragFloat("Shadow Extent", &shadows.extent, .1f, 1, 1000,
	                 "%.1f", ImGuiSliderFlags_AlwaysClamp);
	ImGui::SliderFloat("Shadow Strength", &shadows.strength, 0, 1);
	ImGui::DragFloat("Shadow Depth Bias", &shadows.bias, .00001f, 0,
	                 .02f, "%.5f", ImGuiSliderFlags_AlwaysClamp);
	ImGui::DragFloat("Shadow Normal Bias", &shadows.normalBias, .001f,
	                 0, 1, "%.3f", ImGuiSliderFlags_AlwaysClamp);
}


/// <summary>
/// 表示名を大文字と小文字の区別なく検索する
/// </summary>
bool MatchesNameSearch(std::string_view name, std::string_view search) {
	return search.empty() ||
	       std::ranges::search(name, search, [](unsigned char a, unsigned char b) {
		       return std::tolower(a) == std::tolower(b);
	       }).begin() != name.end();
}

/// <summary>
/// 直前の編集UIの開始・変更・終了を名前と履歴へ反映する
/// </summary>
/// <param name="history">編集内容を記録する履歴</param>
/// <param name="objectId">編集する物体のID</param>
/// <param name="edited">UIで編集した名前</param>
/// <param name="changed">UIが値を変更したか</param>
/// <param name="target">変更を反映する名前</param>
/// <returns>true:値を変更した false:変更なし</returns>
bool ApplyNameEdit(EditorHistory &history, SceneObjectId objectId,
                   std::string &edited, bool changed, std::string &target) {
	const bool activated = ImGui::IsItemActivated();
	const bool deactivated = ImGui::IsItemDeactivated();

	if (activated && !history.BeginRename(objectId)) {
		return false;
	}

	bool applied = false;

	if (changed && target != edited) {
		// 保存などで確定した後、同じ入力欄で編集を続ける場合にも対応する
		if (!history.IsEditing() && !history.BeginRename(objectId)) {
			return false;
		}

		target.swap(edited);
		applied = true;
	}

	// 別の項目へ操作が移った場合は、新しい編集を途中で確定しない
	if (deactivated && !ImGui::IsAnyItemActive()) {
		history.CommitEdit();
	}

	return applied;
}

/// <summary>
/// 直前の編集UIの開始・変更・終了を変形情報と履歴へ反映する
/// </summary>
/// <param name="history">編集内容を記録する履歴</param>
/// <param name="objectId">編集する物体のID</param>
/// <param name="before">UIへ渡す前の変形情報</param>
/// <param name="edited">UIで編集した変形情報</param>
/// <param name="changed">UIが値を変更したか</param>
/// <param name="target">変更を反映する変形情報</param>
/// <returns>true:値を変更した false:変更なし</returns>
bool ApplyTransformEdit(EditorHistory &history, SceneObjectId objectId,
                        const Transform &before, const Transform &edited,
                        bool changed, Transform &target) {
	const bool activated = ImGui::IsItemActivated();
	const bool deactivated = ImGui::IsItemDeactivated();

	if (activated && !history.BeginTransform(objectId, before)) {
		return false;
	}

	bool applied = false;

	if (changed && TransformUtils::IsValid(edited) &&
	    !TransformUtils::AreEqual(before, edited)) {
		// キーボード操作など、変更から始まる場合にも対応する
		if (!history.IsEditing() && !history.BeginTransform(objectId, before)) {
			return false;
		}

		target = edited;
		applied = true;
	}

	// 別の項目へ操作が移った場合は、新しい編集を途中で確定しない
	if (deactivated && !ImGui::IsAnyItemActive()) {
		history.CommitEdit();
	}

	return applied;
}

} // namespace

void InspectorPanel::RequestInspect(SceneObjectId objectId) {
	lockedObjectId_ = 0;
	renameObjectId_ = 0;
	rotationObjectId_ = 0;
	inspectObjectId_ = objectId;
}

void InspectorPanel::RequestRename(SceneObjectId objectId) {
	inspectObjectId_ = 0;
	lockedObjectId_ = 0;
	renameObjectId_ = objectId;
}

void InspectorPanel::Clear() {
	tagDraft_.clear();
	componentSearch_.clear();
	animationBindingSearch_.clear();
	tagObjectId_ = 0;
	tagEditing_ = false;
	audioInspector_.Clear();
	gameplayInspector_.Clear();
	scriptInspector_.Clear();
	inspectObjectId_ = 0;
	lockedObjectId_ = 0;
	renameObjectId_ = 0;
	rotationObjectId_ = 0;
	rotationDegrees_ = {};
	displayedRotation_ = {0.0f, 0.0f, 0.0f, 1.0f};
	modelRequest_ = {};
	visibilityRequest_ = {};
	objectRequest_ = {};
	prefabRequest_ = {};
	scriptInspector_.ResetRequest();
	colliderFitRequest_ = 0;
	assetRevealPath_.clear();
	sceneLocationRequest_.clear();
	triggerActionsInspector_ = {};
	slotModelPath_.clear();
	slotModelRevision_ = 0;
}

const InspectorPanel::ObjectRequest &InspectorPanel::GetObjectRequest() const {
	return objectRequest_;
}

const InspectorPanel::ModelRequest &InspectorPanel::GetModelRequest() const {
	return modelRequest_;
}

const std::filesystem::path &InspectorPanel::GetAssetRevealPath() const {
	return assetRevealPath_;
}

const InspectorPanel::VisibilityRequest &
InspectorPanel::GetVisibilityRequest() const {
	return visibilityRequest_;
}

SceneObjectId InspectorPanel::GetColliderFitRequest() const {
	return colliderFitRequest_;
}

struct InspectorPanel::DrawFrame {
	InspectorPanel &panel;
	const ImGuiSystem &ui;
	Scene &scene;
	EditorHistory &history;
	SceneObjectId selectedObjectId;
	SceneObjectId inspectedObjectId;
	SceneObject *object;
	bool singleSelection;
	ModelManager *models;
	AssetDatabase *assets;
	std::span<const GameActionBinding> inputBindings;
	bool changed = false;
	std::optional<std::optional<AnimationClipComponent>> animationClipChange;
	std::optional<std::optional<DirectionalLightComponent>> directionalLightChange;

	DrawFrame(InspectorPanel &panel, const ImGuiSystem &ui, Scene &scene, EditorHistory &history,
	          SceneObjectId selectedObjectId, SceneObjectId inspectedObjectId, SceneObject &object,
	          bool singleSelection, ModelManager *models, AssetDatabase *assets,
	          std::span<const GameActionBinding> inputBindings)
	    : panel(panel), ui(ui), scene(scene), history(history), selectedObjectId(selectedObjectId),
	      inspectedObjectId(inspectedObjectId), object(&object), singleSelection(singleSelection),
	      models(models), assets(assets), inputBindings(inputBindings) {}

	void DrawName(bool focusName);
	void DrawTag();
	void DrawActive();
	bool DrawTransformHeader(bool canPasteTransform);
	void DrawTransform(bool canPasteTransform);
	void DrawComponentInspectors();
	void DrawMeshAssetField(bool meshOpen);
	void DrawMesh();
	void DrawMeshRenderer();
	void DrawAppearanceColliderAndAudio();
	template<class CanBind>
	void DrawBindingChoices(AnimationClipComponent &player, SceneObjectId slot, SceneObjectId id,
	    decltype(AnimationClipComponent::bindings)::iterator binding, const CanBind &canBind);
	void DrawClipBinding(AnimationClipComponent &player, SceneObjectId slot,
	    const std::vector<const AnimationClipTrack *> &tracks);
	void DrawClipBindings(AnimationClipComponent &player);
	void DrawAnimationClipAsset(AnimationClipComponent &player);
	void DrawAnimationClip();
	void DrawDirectionalLight();
	void DrawLightsTriggersAndCamera();
	bool ComponentItem(const char *name, bool available, bool &hasMatches);
	void DrawAddGeometryAndAudio(bool &hasMatches);
	void DrawAddLightsAndUI(bool &hasMatches);
	void DrawAddPhysicsAndAnimation(bool &hasMatches);
	void DrawAddAppearanceAndGameplay(bool &hasMatches);
	void DrawAddCameraAndTriggerComponents(bool &hasMatches);
	void DrawAddComponentMenu();
	void ApplyAnimationClipChange();
	void ApplyDirectionalLightChange();
};

void InspectorPanel::DrawFrame::DrawName(bool focusName) {
	std::string edited = object->name;

	// 名前や選択物体が変わっても、別の入力欄の編集状態を引き継がない
	const bool locked = panel.lockedObjectId_ != 0;
	const auto label = std::format("{}###ObjectName{}",
	                               locked ? "Name (Locked)" : "Name",
	                               inspectedObjectId);

	if (focusName) {
		ImGui::SetKeyboardFocusHere();
		panel.renameObjectId_ = 0;
	}

	const bool editedValue = ui.InputText(label.c_str(), edited);
	if (ApplyNameEdit(history, inspectedObjectId, edited, editedValue,
	                  object->name)) {
		changed = true;
	}
	if (ImGui::BeginItemTooltip()) {
		ui.Text(std::format("ID: {}", inspectedObjectId));
		ui.Text(locked ? "Right-click to unlock Inspector."
		               : "Right-click to keep Inspector on this object.");
		ImGui::EndTooltip();
	}
	if (ImGui::BeginPopupContextItem("InspectorNameActions")) {
		if (ui.MenuItem(locked ? "Unlock Inspector" : "Lock Inspector")) {
			history.CommitEdit();
			panel.lockedObjectId_ = locked ? 0 : inspectedObjectId;
			panel.rotationObjectId_ = 0;
			object = scene.FindObject(inspectedObjectId);
		}
		ImGui::EndPopup();
	}
}

void InspectorPanel::DrawFrame::DrawTag() {
	if (panel.tagObjectId_ != inspectedObjectId || !panel.tagEditing_)
		panel.tagDraft_ = object->tag;
	panel.tagObjectId_ = inspectedObjectId;
	const auto tagLabel = std::format("Tag###ObjectTag{}", inspectedObjectId);
	ui.InputText(tagLabel.c_str(), panel.tagDraft_);
	panel.tagEditing_ = ImGui::IsItemActive();
	const bool validTag = SceneObject::IsValidTag(panel.tagDraft_);
	if (!validTag)
		ImGui::SetItemTooltip("Tag must contain at most 64 UTF-8 bytes.");
	if (ImGui::IsItemDeactivatedAfterEdit() && panel.tagDraft_ != object->tag &&
	    validTag) {
		history.CommitEdit();
		changed |= history.ApplySceneChanges(
		    [&](Scene &candidate) {
			    auto *edited = candidate.FindObject(inspectedObjectId);
			    if (!edited)
				    return false;
			    edited->tag = panel.tagDraft_;
			    return true;
		    },
		    "Edit Object Tag");
		object = scene.FindObject(inspectedObjectId);
	}
}

void InspectorPanel::DrawFrame::DrawActive() {
	bool active = object->active;

	if (ImGui::Checkbox("Active", &active)) {
		const SceneObjectId targets[]{inspectedObjectId};
		changed |= history.SetActive(targets, active);
		// グループ履歴の確定でシーンの物体を置き換えるため、参照を取得し直す。
		object = scene.FindObject(inspectedObjectId);
	}

	if (object->active && !SceneActivity::IsActive(scene, inspectedObjectId))
		ui.Text("Inactive in Hierarchy");
	ui.Separator();
}

bool InspectorPanel::DrawFrame::DrawTransformHeader(bool canPasteTransform) {
	const bool expanded = ui.CollapsingHeader("Local Transform###Transform");

	if (ImGui::BeginPopupContextItem("TransformTools")) {
		if (!singleSelection || inspectedObjectId != selectedObjectId)
			ImGui::TextDisabled("Inspected object only");

		if (ui.MenuItem("Copy Transform")) {
			panel.objectRequest_ = {ObjectAction::COPY_TRANSFORM, inspectedObjectId};
		}

		if (canPasteTransform && ui.MenuItem("Paste Transform")) {
			panel.objectRequest_ = {ObjectAction::PASTE_TRANSFORM, inspectedObjectId};
		}

		if (!TransformUtils::AreEqual(object->transform, Transform{}) &&
		    ui.MenuItem("Reset Transform")) {
			panel.objectRequest_ = {ObjectAction::RESET_TRANSFORM, inspectedObjectId};
		}

		ImGui::EndPopup();
	}

	return expanded;
}

void InspectorPanel::DrawFrame::DrawTransform(bool canPasteTransform) {
	if (DrawTransformHeader(canPasteTransform)) {
		Transform &transform = object->transform;

		{
			const Transform before = transform;
			Transform edited = before;

			const bool editedValue = ui.DragFloat3(
			    "Position", edited.translation, 0.01f, -10000.0f, 10000.0f);

			if (ApplyTransformEdit(history, inspectedObjectId, before, edited,
			                       editedValue, transform)) {
				changed = true;
			}
		}

		{
			const Transform before = transform;
			Transform edited = before;

			Transform displayed;
			displayed.rotation = panel.displayedRotation_;
			Transform current;
			current.rotation = before.rotation;

			// 選択変更、Undo・Redo、ギズモ操作などの外部変更だけ再変換する
			if (panel.rotationObjectId_ != inspectedObjectId ||
			    !TransformUtils::AreEqual(displayed, current)) {
				const auto radians =
				    TransformUtils::RotationToEuler(before.rotation);

				panel.rotationDegrees_ = {
				    DirectX::XMConvertToDegrees(radians.x),
				    DirectX::XMConvertToDegrees(radians.y),
				    DirectX::XMConvertToDegrees(radians.z),
				};
				panel.rotationObjectId_ = inspectedObjectId;
			}

			const bool editedValue = ui.DragFloat3(
			    "Rotation", panel.rotationDegrees_, 0.5f, -360.0f, 360.0f, "%.1f");

			// 表示は度数、シーンの保持値は単位クォータニオン
			if (editedValue) {
				edited.rotation = TransformUtils::RotationFromEuler({
				    DirectX::XMConvertToRadians(panel.rotationDegrees_.x),
				    DirectX::XMConvertToRadians(panel.rotationDegrees_.y),
				    DirectX::XMConvertToRadians(panel.rotationDegrees_.z),
				});
			}

			if (ApplyTransformEdit(history, inspectedObjectId, before, edited,
			                       editedValue, transform)) {
				changed = true;
			}

			panel.displayedRotation_ = transform.rotation;
		}

		{
			const Transform before = transform;
			Transform edited = before;

			const bool editedValue =
			    ui.DragFloat3("Scale", edited.scale, 0.01f, 0.001f, 1000.0f);

			if (ApplyTransformEdit(history, inspectedObjectId, before, edited,
			                       editedValue, transform)) {
				changed = true;
			}
		}
	}
}

void InspectorPanel::DrawFrame::DrawComponentInspectors() {
	panel.prefabRequest_ = PrefabInspector{}.Draw(
	    ui, scene, inspectedObjectId, true, singleSelection ? selectedObjectId : 0);
	changed |=
	    RigidBodyInspector{}.Draw(ui, inspectedObjectId, *object, history);
	changed |= UIInspector{}.Draw(
	    ui, inspectedObjectId, *object, history,
	    assets ? std::span<const std::filesystem::path>{assets->GetTextures()}
	           : std::span<const std::filesystem::path>{});
	changed |= panel.scriptInspector_.Draw(
	    ui, scene, inspectedObjectId, *object, history,
	    assets ? std::span<const std::filesystem::path>{assets->GetScripts()}
	           : std::span<const std::filesystem::path>{},
	    assets ? std::span<const std::filesystem::path>{assets->GetPrefabs()}
	           : std::span<const std::filesystem::path>{},
	    assets ? std::span<const std::filesystem::path>{assets->GetSceneTargets()}
	           : std::span<const std::filesystem::path>{});
	changed |=
	    MotionPathInspector{}.Draw(ui, inspectedObjectId, *object, history);
	changed |= ParticleEmitterInspector{}.Draw(
	    ui, inspectedObjectId, *object, history,
	    assets ? std::span<const std::filesystem::path>{assets->GetTextures()}
	           : std::span<const std::filesystem::path>{});
	changed |= AnimatorInspector{}.Draw(ui, inspectedObjectId, *object, history,
	                                    models);
	changed |= TransformAnimationInspector{}.Draw(ui, inspectedObjectId,
	                                              *object, history);
}

void InspectorPanel::DrawFrame::DrawMeshAssetField(bool meshOpen) {
	if (!meshOpen) {
		return;
	}
	const bool hasModelCandidates = assets && !assets->GetModels().empty();
	if (!object->mesh->modelPath.empty() || hasModelCandidates) {
		const auto label = std::format(
		    "{}###MeshAsset{}",
		    object->mesh->modelPath.empty()
		        ? "Drop model here"
		        : PathUtils::ToUtf8(object->mesh->modelPath.filename()),
		    inspectedObjectId);

		if (ImGui::Button(label.c_str(),
		                  {ImGui::GetContentRegionAvail().x, 0.0f}) &&
		    !object->mesh->modelPath.empty()) {
			panel.assetRevealPath_ = object->mesh->modelPath;
		}

		if (auto path = AssetDragDrop::AcceptTarget(AssetDragDrop::Kind::MODEL);
		    !path.empty()) {
			panel.modelRequest_ = {inspectedObjectId, std::move(path)};
		}

		if (object->mesh->modelPath.empty()) {
			ImGui::SetItemTooltip("Drag a model from Assets to assign it.");
		} else {
			ImGui::SetItemTooltip(
			    "%s\nClick to reveal in Assets.%s",
			    PathUtils::ToUtf8(object->mesh->modelPath).c_str(),
			    hasModelCandidates ? " Drop a model here to replace it." : "");
		}
	} else {
		ImGui::TextDisabled("Import a model in Assets to assign it here.");
	}
}

void InspectorPanel::DrawFrame::DrawMesh() {
	bool meshOpen = false;
	if (object->mesh) {
		meshOpen = ui.CollapsingHeader("Mesh");
		ImGui::SetItemTooltip("Right-click for mesh actions.");
		if (ImGui::BeginPopupContextItem("MeshActions")) {
			if (!object->mesh->modelPath.empty()) {
				if (ImGui::MenuItem("Preload on Scene Load", nullptr, object->mesh->preload)) {
					auto mesh = *object->mesh;
					mesh.preload = !mesh.preload;
					changed |= history.SetMesh(inspectedObjectId, std::move(mesh));
				}
			}
			if (ui.MenuItem("Remove Mesh"))
				panel.objectRequest_ = {ObjectAction::REMOVE_MESH, inspectedObjectId};
			ImGui::EndPopup();
		}
	}
	DrawMeshAssetField(meshOpen);
}

void InspectorPanel::DrawFrame::DrawMeshRenderer() {
	bool rendererOpen = false;
	if (object->meshRenderer) {
		rendererOpen = ui.CollapsingHeader("Mesh Renderer");
		ImGui::SetItemTooltip("Right-click for renderer actions.");
		if (ImGui::BeginPopupContextItem("MeshRendererActions")) {
			if (ui.MenuItem("Remove Mesh Renderer", nullptr, true))
				panel.objectRequest_ = {ObjectAction::REMOVE_MESH_RENDERER, inspectedObjectId};
			ImGui::EndPopup();
		}
	}
	if (rendererOpen) {
		bool visible = object->meshRenderer->visible;

		if (ImGui::Checkbox("Visible", &visible)) {
			panel.visibilityRequest_ = {inspectedObjectId, visible};
		}

		if (models && assets) {
			if (object->HasMesh() &&
			    !models->FindLoaded(object->mesh->modelPath) &&
			    (panel.slotModelPath_ != object->mesh->modelPath ||
			     panel.slotModelRevision_ != models->GetCacheRevision())) {
				auto attempted = object->mesh->modelPath;
				models->Load(attempted);
				panel.slotModelPath_.swap(attempted);
				panel.slotModelRevision_ = models->GetCacheRevision();
			}

			changed |= panel.textureSlots_.Draw(
			    ui, inspectedObjectId, *object, history, *models, *assets,
			    panel.assetRevealPath_);
		}

	}
}

void InspectorPanel::DrawFrame::DrawAppearanceColliderAndAudio() {
	changed |=
	    ColorTintInspector{}.Draw(ui, inspectedObjectId, *object, history);

	bool fitRequested = false;
	changed |= ColliderInspector{}.Draw(ui, scene, inspectedObjectId, *object,
	                                    history, fitRequested);
	if (fitRequested)
		panel.colliderFitRequest_ = inspectedObjectId;

	changed |= panel.audioInspector_.Draw(ui, inspectedObjectId, *object, history,
	                                assets, panel.assetRevealPath_);
}

template<class CanBind>
void InspectorPanel::DrawFrame::DrawBindingChoices(AnimationClipComponent &player, SceneObjectId slot, SceneObjectId id,
    decltype(AnimationClipComponent::bindings)::iterator binding, const CanBind &canBind) {
	if (ImGui::IsWindowAppearing()) {
		panel.animationBindingSearch_.clear();
		ImGui::SetKeyboardFocusHere();
	}
	ui.InputText("Search", panel.animationBindingSearch_);
	if (ImGui::Selectable("None", id == 0) &&
	    binding != player.bindings.end())
		binding->second = 0;
	bool found = false;
	for (const auto &[candidateId, candidate] : scene.GetObjects()) {
		if (!canBind(candidate))
			continue;
		const auto idText = std::to_string(candidateId);
		const auto name = std::format("{} (ID {})",
		    candidate.name.empty() ? "Object" : candidate.name,
		    idText);
		if (!MatchesNameSearch(name, panel.animationBindingSearch_))
			continue;
		found = true;
		const auto candidateLabel = name + "###" + idText;
		if (ImGui::Selectable(candidateLabel.c_str(), candidateId == id)) {
			if (binding == player.bindings.end())
				player.bindings.emplace_back(slot, candidateId);
			else
				binding->second = candidateId;
			break;
		}
	}
	if (!found) {
		ImGui::TextDisabled("No compatible objects match.");
	}
	ImGui::EndCombo();
}

void InspectorPanel::DrawFrame::DrawClipBinding(AnimationClipComponent &player, SceneObjectId slot,
    const std::vector<const AnimationClipTrack *> &tracks) {
	const auto canBind = [&](const SceneObject &candidate) {
		return std::ranges::all_of(tracks, [&](const auto *track) {
			return candidate.CanAnimate(*track);
		});
	};
	const auto binding = std::ranges::find_if(player.bindings, [&](const auto &entry) {
		return entry.first == slot;
	});
	const auto id = binding == player.bindings.end() ? 0 : binding->second;
	const auto *target = scene.FindObject(id);
	const bool incompatible = target && !canBind(*target);
	std::string preview = "(None)";
	if (target) {
		preview = target->name.empty() ? "Object" : target->name;
		if (incompatible) {
			preview = "Incompatible: " + preview;
		}
	} else if (id != 0) {
		preview = std::format("Missing object (ID {})", id);
	}
	ImGui::PushID(static_cast<int>(slot));
	const auto field = std::format("Binding {}", slot);
	const bool chooseTarget = ImGui::BeginCombo(
	    field.c_str(), preview.c_str(), ImGuiComboFlags_HeightLarge);
	if (incompatible) {
		ImGui::SetItemTooltip(
		    "%s\nThe target cannot animate every track in this binding.",
		    preview.c_str());
	} else if (!target && id != 0) {
		ImGui::SetItemTooltip("%s", preview.c_str());
	}
	if (chooseTarget) {
		DrawBindingChoices(player, slot, id, binding, canBind);
	}
	ImGui::PopID();
}

void InspectorPanel::DrawFrame::DrawClipBindings(AnimationClipComponent &player) {
	if (!player.asset.empty() && ImGui::TreeNode("Clip Bindings")) {
		AnimationClipComponent assetClip;
		std::string error;
		if (AnimationClipAsset::Load(player.asset, assetClip, error)) {
			std::map<SceneObjectId, std::vector<const AnimationClipTrack *>> tracksBySlot;
			for (const auto &track : assetClip.tracks)
				tracksBySlot[track.target].push_back(&track);
			for (const auto &[slot, tracks] : tracksBySlot) {
				DrawClipBinding(player, slot, tracks);
			}
		} else {
			ui.Text(error);
		}
		ImGui::TreePop();
	}
}

void InspectorPanel::DrawFrame::DrawAnimationClipAsset(AnimationClipComponent &player) {
	const auto label = player.asset.empty() ? std::string("(None)")
	                                        : PathUtils::ToUtf8(player.asset.filename());
	const auto selectClip = [&](const std::filesystem::path &path) {
		if (player.asset != path) {
			player.asset = path;
			player.bindings.clear();
		}
	};

	const bool showClipField = !player.asset.empty() ||
	                           (assets && !assets->GetAnimationClips().empty());
	if (showClipField && ImGui::BeginCombo("Animation Clip", label.c_str())) {
		if (ImGui::Selectable("None", player.asset.empty()))
			selectClip({});
		if (assets)
			for (const auto &path : assets->GetAnimationClips()) {
				const auto name = PathUtils::ToUtf8(path.lexically_relative(
				    assets->GetRootDirectory()));
				if (ImGui::Selectable(name.c_str(), path == player.asset))
					selectClip(path);
			}
		ImGui::EndCombo();
	}
	if (showClipField) {
		if (const auto dropped = AssetDragDrop::AcceptTarget(AssetDragDrop::Kind::ANIMATION_CLIP);
		    !dropped.empty())
			selectClip(dropped);
	}
}

void InspectorPanel::DrawFrame::DrawAnimationClip() {
	bool animationClipOpen = false;
	if (object->animationClip) {
		const bool usesAsset = object->animationClip->usesAsset;
		if (usesAsset) {
			animationClipOpen = ui.CollapsingHeader("Animation Player");
			ImGui::SetItemTooltip("Right-click for animation component actions.");
		} else {
			ui.Text("Legacy Animation Clip");
			ImGui::SetItemTooltip("%.2f s  /  %zu tracks\nRight-click for clip actions.",
			                      object->animationClip->duration, object->animationClip->tracks.size());
		}
		if (ImGui::BeginPopupContextItem("AnimationClipActions")) {
			if (ui.MenuItem(usesAsset ? "Remove Animation Player" : "Remove Animation Clip"))
				animationClipChange.emplace(std::nullopt);
			ImGui::EndPopup();
		}
	}
	if (animationClipOpen) {
		auto player = *object->animationClip;
		DrawAnimationClipAsset(player);

		if (!player.asset.empty()) {
			ImGui::Checkbox("Play on Start##AnimationPlayer", &player.playOnStart);
			ImGui::SameLine();
			ImGui::Checkbox("Loop##AnimationPlayer", &player.loop);
		}
		DrawClipBindings(player);
		if (!animationClipChange && player != *object->animationClip)
			animationClipChange.emplace(std::move(player));
	}
}

void InspectorPanel::DrawFrame::DrawDirectionalLight() {
	if (object->directionalLight) {
		ui.Text("Directional Light");
		bool editDirectionalLight = false;
		ImGui::SetItemTooltip("Right-click for directional light actions.");
		if (ImGui::BeginPopupContextItem("DirectionalLightActions")) {
			editDirectionalLight = ui.MenuItem("Edit Directional Light...");
			if (ui.MenuItem("Remove Directional Light")) {
				directionalLightChange.emplace(std::nullopt);
			}
			ImGui::EndPopup();
		}
		if (editDirectionalLight) {
			panel.directionalLightDraft_ = *object->directionalLight;
			ui.OpenPopup("Edit Directional Light");
		}

		if (ui.BeginPopupModal("Edit Directional Light")) {
			auto &draft = panel.directionalLightDraft_;
			ImGui::ColorEdit3("Light Color", draft.color.data());
			ImGui::SliderFloat("Light Intensity", &draft.intensity, 0.0f,
			                   DirectionalLightData::kMaxIntensity);
			DrawDirectionalShadows(draft.shadows);

			const bool changedLight = draft != *object->directionalLight;
			if (changedLight && draft.IsValid()) {
				if (ui.Button("Apply")) {
					directionalLightChange.emplace(draft);
					ui.CloseCurrentPopup();
				}
				ui.SameLine();
			}

			if (ui.Button(changedLight ? "Cancel" : "Close")) {
				ui.CloseCurrentPopup();
			}
			ui.EndPopup();
		}
	}
}

void InspectorPanel::DrawFrame::DrawLightsTriggersAndCamera() {
	changed |=
	    PointLightInspector{}.Draw(ui, inspectedObjectId, *object, history);
	changed |=
	    SpotLightInspector{}.Draw(ui, inspectedObjectId, *object, history);

	changed |= panel.triggerActionsInspector_.Draw(
	    ui, scene, inspectedObjectId, *object, history,
	    panel.sceneLocationRequest_,
	    assets ? std::span<const std::filesystem::path>(assets->GetSceneTargets())
	           : std::span<const std::filesystem::path>{},
	    inputBindings);

	CameraInspector::Request cameraRequest;
	changed |= CameraInspector{}.Draw(ui, inspectedObjectId, *object, history,
	                                  cameraRequest);

	if (cameraRequest.action == CameraInspector::Action::PLAY_FROM_CAMERA) {
		panel.objectRequest_ = {ObjectAction::PLAY_FROM_CAMERA,
		                  cameraRequest.objectId};
	} else if (cameraRequest.action == CameraInspector::Action::ALIGN_VIEW) {
		panel.objectRequest_ = {ObjectAction::ALIGN_CAMERA_VIEW,
		                  cameraRequest.objectId};
	} else if (cameraRequest.action == CameraInspector::Action::MAKE_PRIMARY) {
		panel.objectRequest_ = {ObjectAction::MAKE_PRIMARY_CAMERA,
		                  cameraRequest.objectId};
	}

	changed |= panel.gameplayInspector_.Draw(
	    ui, scene, inspectedObjectId, *object, history);
}

bool InspectorPanel::DrawFrame::ComponentItem(const char *name, bool available, bool &hasMatches) {
	if (!available || !MatchesNameSearch(name, panel.componentSearch_)) {
		return false;
	}
	hasMatches = true;
	return ui.MenuItem(name);
}

void InspectorPanel::DrawFrame::DrawAddGeometryAndAudio(bool &hasMatches) {
	if (ComponentItem("Mesh", !object->mesh, hasMatches)) {
		panel.objectRequest_ = {ObjectAction::ADD_MESH, inspectedObjectId};
	}

	if (ComponentItem("Mesh Renderer", !object->meshRenderer, hasMatches)) {
		panel.objectRequest_ = {ObjectAction::ADD_MESH_RENDERER,
		                  inspectedObjectId};
	}

	if (ComponentItem("Collider", !object->collider, hasMatches))
		panel.colliderFitRequest_ = inspectedObjectId;

	if (ComponentItem("Audio Source", !object->audioSource, hasMatches))
		changed |= history.SetAudioSource(inspectedObjectId,
		                                  AudioSourceComponent{});
	if (ComponentItem("Audio Listener", !object->audioListener, hasMatches))
		changed |= history.SetAudioListener(inspectedObjectId,
		                                    AudioListenerComponent{});
}

void InspectorPanel::DrawFrame::DrawAddLightsAndUI(bool &hasMatches) {
	if (ComponentItem("Directional Light", !object->directionalLight, hasMatches)) {
		directionalLightChange.emplace(DirectionalLightComponent{});
	}

	if (ComponentItem("Point Light", !object->pointLight, hasMatches)) {
		changed |=
		    history.SetPointLight(inspectedObjectId, PointLightComponent{});
	}

	if (!object->canvas && !object->rectTransform) {
		if (ComponentItem("Canvas", true, hasMatches))
			changed |= history.SetCanvas(inspectedObjectId, CanvasComponent{});
		if (ComponentItem("Rect Transform", true, hasMatches))
			changed |= history.SetRectTransform(inspectedObjectId,
			                                    RectTransformComponent{});
	}
	if (object->rectTransform) {
		if (ComponentItem("UI Button", !object->button, hasMatches))
			changed |= history.SetButton(inspectedObjectId, ButtonComponent{});
		if (ComponentItem("UI Text", !object->text, hasMatches))
			changed |= history.SetText(inspectedObjectId, TextComponent{});
		if (ComponentItem("UI Image", !object->image, hasMatches))
			changed |= history.SetImage(inspectedObjectId, ImageComponent{});
	}
}

void InspectorPanel::DrawFrame::DrawAddPhysicsAndAnimation(bool &hasMatches) {
	if (ComponentItem("Rigid Body", !object->rigidBody, hasMatches))
		changed |=
		    history.SetRigidBody(inspectedObjectId, RigidBodySettings{});
	if (ComponentItem("Lua Script", !object->script, hasMatches))
		changed |= history.SetScript(inspectedObjectId, ScriptComponent{});

	if (ComponentItem("Animator", !object->animator, hasMatches))
		changed |=
		    history.SetAnimator(inspectedObjectId, AnimatorComponent{});
	if (ComponentItem("Particle Emitter", !object->particleEmitter, hasMatches))
		changed |= history.SetParticleEmitter(inspectedObjectId,
		                                      ParticleEmitterComponent{});
	if (ComponentItem("Transform Animation", !object->transformAnimation, hasMatches))
		changed |= history.SetTransformAnimation(
		    inspectedObjectId, TransformAnimationComponent{});
	if (ComponentItem("Motion Path", !object->motionPath, hasMatches)) {
		changed |=
		    history.SetMotionPath(inspectedObjectId, MotionPathComponent{});
	}
}

void InspectorPanel::DrawFrame::DrawAddAppearanceAndGameplay(bool &hasMatches) {
	if (ComponentItem("Spot Light", !object->spotLight, hasMatches)) {
		changed |=
		    history.SetSpotLight(inspectedObjectId, SpotLightComponent{});
	}

	if (ComponentItem("Color Tint", !object->colorTint, hasMatches)) {
		changed |= history.SetColorTint(inspectedObjectId, ColorTint{});
	}

	if (ComponentItem("Character Controller", !object->character, hasMatches)) {
		changed |=
		    history.SetCharacter(inspectedObjectId, CharacterSettings{});
	}

	if (ComponentItem("Camera", !object->camera, hasMatches)) {
		panel.objectRequest_ = {ObjectAction::ADD_CAMERA, inspectedObjectId};
	}
}

void InspectorPanel::DrawFrame::DrawAddCameraAndTriggerComponents(bool &hasMatches) {
	if (ComponentItem("Follow Camera", !object->followCamera, hasMatches)) {
		changed |= history.SetFollowCamera(inspectedObjectId,
		                                   FollowCameraSettings{});
	}

	if (ComponentItem("Animation Player", !object->animationClip, hasMatches)) {
		AnimationClipComponent player;
		player.usesAsset = true;
		animationClipChange.emplace(std::move(player));
	}

	if (ComponentItem("Trigger Actions", !object->triggerActions, hasMatches)) {
		changed |= history.SetTriggerActions(inspectedObjectId,
		                                     TriggerActionsComponent{});
	}

	if (ComponentItem("Respawn", !object->respawn, hasMatches)) {
		changed |= history.SetRespawn(inspectedObjectId, RespawnSettings{});
	}
}

void InspectorPanel::DrawFrame::DrawAddComponentMenu() {
	ui.Separator();

	const auto componentScope = std::to_string(inspectedObjectId);
	ImGui::PushID(componentScope.c_str());

	const bool openingComponents = ui.Button("Add Component");
	if (openingComponents) {
		panel.componentSearch_.clear();
		ImGui::OpenPopup("AddComponentMenu");
	}

	if (ImGui::BeginPopup("AddComponentMenu")) {
		if (openingComponents) {
			ImGui::SetKeyboardFocusHere();
		}
		ImGui::SetNextItemWidth(240.0f);
		ui.InputText("Search###ComponentSearch", panel.componentSearch_);
		ui.Separator();

		bool hasMatches = false;
		DrawAddGeometryAndAudio(hasMatches);
		DrawAddLightsAndUI(hasMatches);
		DrawAddPhysicsAndAnimation(hasMatches);
		DrawAddAppearanceAndGameplay(hasMatches);
		DrawAddCameraAndTriggerComponents(hasMatches);

		if (!hasMatches) {
			ui.Text(panel.componentSearch_.empty() ? "No components available."
			                                 : "No available components match the search.");
		}
		ImGui::EndPopup();
	}

	ImGui::PopID();
}

void InspectorPanel::DrawFrame::ApplyAnimationClipChange() {
	if (animationClipChange) {
		history.CommitEdit();
		changed |= history.ApplySceneChanges(
		    [&](Scene &candidate) {
			    auto *target = candidate.FindObject(inspectedObjectId);
			    if (!target)
				    return false;
			    target->animationClip = *animationClipChange;
			    return true;
		    },
		    "Edit Animation Player");
	}
}

void InspectorPanel::DrawFrame::ApplyDirectionalLightChange() {
	if (directionalLightChange) {
		history.CommitEdit();
		changed |= history.ApplySceneChanges(
		    [&](Scene &candidate) {
			    auto *edited = candidate.FindObject(inspectedObjectId);
			    if (!edited)
				    return false;

			    edited->directionalLight = *directionalLightChange;

			    if (edited->directionalLight &&
			        edited->directionalLight->shadows.enabled) {
				    // 影を有効にした平行光へ、影の担当を移す。
				    for (const auto &[id, other] : candidate.GetObjects()) {
					    if (id != inspectedObjectId && other.directionalLight &&
					        other.directionalLight->shadows.enabled) {
						    candidate.FindObject(id)->directionalLight->shadows.enabled =
						        false;
					    }
				    }
			    }

			    return true;
		    },
		    "Edit Directional Light");
	}
}

bool InspectorPanel::Draw(
    const ImGuiSystem &ui, Scene &scene, SceneObjectId selectedObjectId, bool singleSelection,
    EditorHistory &history, bool canPasteTransform, ModelManager *models,
    AssetDatabase *assets,
    std::span<const GameActionBinding> inputBindings) {
	objectRequest_ = {};
	prefabRequest_ = {};
	scriptInspector_.ResetRequest();
	colliderFitRequest_ = 0;
	modelRequest_ = {};
	assetRevealPath_.clear();
	sceneLocationRequest_.clear();
	visibilityRequest_ = {};

	if (lockedObjectId_ != 0 && !scene.Contains(lockedObjectId_)) {
		lockedObjectId_ = 0;
	}

	const bool focusName =
	    renameObjectId_ != 0 && renameObjectId_ == selectedObjectId;
	const bool focusInspect = inspectObjectId_ != 0 &&
	                          inspectObjectId_ == selectedObjectId &&
	                          scene.Contains(inspectObjectId_);
	inspectObjectId_ = 0;

	if (focusName || focusInspect) {
		ImGui::SetNextWindowCollapsed(false);
		ImGui::SetNextWindowFocus();
	} else {
		renameObjectId_ = 0;
	}

	const bool windowVisible = ui.BeginWindow("Inspector");

	if (focusName || focusInspect) {
		ui.FocusWindow("Inspector");
	}

	if (!windowVisible) {
		ui.EndWindow();
		return false;
	}

	const SceneObjectId inspectedObjectId =
	    lockedObjectId_ != 0 ? lockedObjectId_ : selectedObjectId;
	SceneObject *object = scene.FindObject(inspectedObjectId);

	if (!object) {
		renameObjectId_ = 0;
		rotationObjectId_ = 0;
		ui.Text("No object selected.");
		ui.EndWindow();
		return false;
	}

	DrawFrame frame{*this, ui, scene, history, selectedObjectId, inspectedObjectId,
	                *object, singleSelection, models, assets, inputBindings};
	frame.DrawName(focusName);
	frame.DrawTag();
	frame.DrawActive();
	frame.DrawTransform(canPasteTransform);
	frame.DrawComponentInspectors();
	frame.DrawMesh();
	frame.DrawMeshRenderer();
	frame.DrawAppearanceColliderAndAudio();
	frame.DrawAnimationClip();
	frame.DrawDirectionalLight();
	frame.DrawLightsTriggersAndCamera();
	frame.DrawAddComponentMenu();
	frame.ApplyAnimationClipChange();
	frame.ApplyDirectionalLightChange();
	ui.EndWindow();
	return frame.changed;
}

namespace {
void DrawReadOnlyIdentity(const ImGuiSystem &ui, const Scene &scene,
                          SceneObjectId selectedObjectId, const SceneObject &object) {
	ui.Text(std::format("Name: {}", object.name));
	if (ImGui::BeginItemTooltip()) {
		ui.Text(std::format("ID: {}", selectedObjectId));
		ImGui::EndTooltip();
	}
	if (!object.tag.empty())
		ui.Text(std::format("Tag: {}", object.tag));
	ui.Text(object.active ? "Active: Yes" : "Active: No");
	if (object.active && !SceneActivity::IsActive(scene, selectedObjectId))
		ui.Text("Inactive in Hierarchy");
}

std::optional<Transform> DrawReadOnlyTransform(const ImGuiSystem &ui,
                                               const Transform &transform) {
	std::optional<Transform> copied;

	const bool transformOpen = ui.CollapsingHeader("Local Transform###Transform");
	if (TransformUtils::IsValid(transform)) {
		ImGui::SetItemTooltip("Right-click to copy the current transform.");
		if (ImGui::BeginPopupContextItem("RuntimeTransformActions")) {
			if (ui.MenuItem("Copy Transform")) {
				copied = transform;
			}
			ImGui::EndPopup();
		}
	}

	if (transformOpen) {
		const auto rotation = TransformUtils::RotationToEuler(transform.rotation);
		ImGui::Text("Position: %.3f, %.3f, %.3f", transform.translation.x,
		            transform.translation.y, transform.translation.z);
		ImGui::Text("Rotation: %.3f, %.3f, %.3f deg",
		            DirectX::XMConvertToDegrees(rotation.x),
		            DirectX::XMConvertToDegrees(rotation.y),
		            DirectX::XMConvertToDegrees(rotation.z));
		ImGui::Text("Scale: %.3f, %.3f, %.3f", transform.scale.x,
		            transform.scale.y, transform.scale.z);
	}
	return copied;
}

void DrawReadOnlyMesh(const ImGuiSystem &ui, const SceneObject &object) {
	if (object.mesh) {
		if (object.HasMesh()) {
			const auto &path = object.mesh->modelPath;
			ui.Text("Mesh: " + PathUtils::ToUtf8(path.filename()));
			if (ImGui::BeginItemTooltip()) {
				ImGui::TextUnformatted(PathUtils::ToUtf8(path).c_str());
				ImGui::EndTooltip();
			}
		} else {
			ui.Text("Mesh (no model)");
		}
	}

	if (object.meshRenderer) {
		const auto &renderer = *object.meshRenderer;
		const bool hasUvTransform = renderer.HasUvTransform();
		if (!hasUvTransform && renderer.materials.slots.empty() &&
		    renderer.textures.slots.empty()) {
			ui.Text(renderer.visible ? "Mesh Renderer (visible)" : "Mesh Renderer (hidden)");
		} else if (ui.CollapsingHeader("Mesh Renderer")) {
			ui.Text(renderer.visible ? "Visible: Yes" : "Visible: No");
			if (hasUvTransform) {
				ui.Text(std::format("UV Tiling: {:.3f}, {:.3f}",
				                    renderer.uvScale[0], renderer.uvScale[1]));
				ui.Text(std::format("UV Offset: {:.3f}, {:.3f}",
				                    renderer.uvOffset[0], renderer.uvOffset[1]));
			}

			for (const auto &[slot, path] : renderer.materials.slots)
				ui.Text(std::format("Material Slot {}: {}", slot, PathUtils::ToUtf8(path)));
			for (const auto &[slot, path] : renderer.textures.slots)
				ui.Text(std::format("Texture Slot {}: {}", slot, PathUtils::ToUtf8(path)));
		}
	}
}

void DrawReadOnlyCollider(const ImGuiSystem &ui, const SceneObject &object) {
	if (object.collider && ui.CollapsingHeader("Collider")) {
		const auto &collider = *object.collider;
		ImGui::Text("Collider Center: %.3f, %.3f, %.3f", collider.center.x,
		            collider.center.y, collider.center.z);
		ui.Text(collider.shape == Collider::Shape::BOX      ? "Shape: Box"
		        : collider.shape == Collider::Shape::SPHERE ? "Shape: Sphere"
		                                                    : "Shape: Capsule");
		if (collider.shape == Collider::Shape::BOX) {
			ImGui::Text("Collider Size: %.2f, %.2f, %.2f",
			            double(collider.halfExtents.x) * 2,
			            double(collider.halfExtents.y) * 2,
			            double(collider.halfExtents.z) * 2);
		} else {
			ui.Text(std::format("Radius: {:.3f}", collider.radius));
			if (collider.shape == Collider::Shape::CAPSULE)
				ui.Text(std::format("Cylinder Height: {:.3f}",
				                    double(collider.halfHeight) * 2));
		}

		if (collider.isTrigger)
			ui.Text("Is Trigger: Yes");
		if (collider.filter != CollisionFilter{}) {
			ui.Text(std::format("Collision Layer: {}", collider.filter.layer));
			ui.Text(std::format("Collides With: 0x{:08X}", collider.filter.mask));
		}
	}
}

void DrawReadOnlyAnimationAndEffects(const ImGuiSystem &ui, const SceneObject &object) {
	if (object.directionalLight) {
		ImGui::Text("Directional Light Intensity: %.2f", object.directionalLight->intensity);
	}
	MotionPathInspector{}.DrawReadOnly(ui, object);
	TransformAnimationInspector{}.DrawReadOnly(ui, object);
	if (object.animationClip) {
		const auto &clip = *object.animationClip;
		if (clip.usesAsset) {
			const auto name = clip.asset.empty() ? "no clip" : PathUtils::ToUtf8(clip.asset.filename());
			ui.Text("Animation Player (" + name + ")");
		} else {
			ui.Text("Legacy Animation Clip");
			ImGui::SetItemTooltip("%.2f s  /  %zu tracks", clip.duration, clip.tracks.size());
		}
	}
	ParticleEmitterInspector{}.DrawReadOnly(ui, object);
	AnimatorInspector{}.DrawReadOnly(ui, object);
}

void DrawReadOnlyCharacterAndCamera(const ImGuiSystem &ui, const SceneObject &object) {
	if (object.character && ui.CollapsingHeader("Character Controller")) {
		const auto &settings = *object.character;
		ImGui::Text("Move Speed: %.3f", settings.moveSpeed);
		ImGui::Text("Jump Speed: %.3f", settings.jumpSpeed);
		ImGui::Text("Gravity: %.3f", settings.gravity);
		ImGui::Text("Terminal Speed: %.3f", settings.terminalSpeed);
		ImGui::Text("Coyote Time: %.3f s", settings.coyoteTime);
		ImGui::Text("Jump Buffer Time: %.3f s", settings.jumpBufferTime);
	}

	if (object.camera && ui.CollapsingHeader("Camera")) {
		const auto &camera = *object.camera;
		ui.Text(camera.primary ? "Primary: Yes" : "Primary: No");
		ImGui::Text("Vertical FOV: %.3f", camera.settings.verticalFovDegrees);
		ImGui::Text("Clip Range: %.3f - %.3f", camera.settings.nearClip,
		            camera.settings.farClip);
	}

	if (object.colorTint && ui.CollapsingHeader("Color Tint")) {
		const auto &color = object.colorTint->color;
		ImGui::Text("RGB: %.3f, %.3f, %.3f", color.x, color.y, color.z);
	}
}

void DrawReadOnlyFollowAndRespawn(const ImGuiSystem &ui, const Scene &scene, const SceneObject &object) {
	if (object.followCamera && ui.CollapsingHeader("Follow Camera")) {
		const auto &settings = *object.followCamera;
		const auto *target = scene.FindObject(settings.target);
		ui.Text(std::format("Target: {} (ID {})",
		                    target ? target->name : "None", settings.target));
		ImGui::Text("Camera Offset: %.3f, %.3f, %.3f", settings.offset.x,
		            settings.offset.y, settings.offset.z);
		ImGui::Text("Look Offset: %.3f, %.3f, %.3f", settings.lookOffset.x,
		            settings.lookOffset.y, settings.lookOffset.z);
		ImGui::Text("Follow Smoothing: %.3f", settings.smoothing);
		ui.Text(settings.orbit.enabled ? "Orbit Input: Yes" : "Orbit Input: No");

		if (settings.orbit.enabled) {
			ui.Text(std::format(
			    "Mouse: {:.2f} / Stick: {:.2f} deg/s / Zoom: {:.2f}",
			    settings.orbit.mouseSensitivity, settings.orbit.stickSpeed,
			    settings.orbit.zoomSensitivity));
			ui.Text(std::format(
			    "Pitch: {:.2f} to {:.2f} / Distance: {:.2f} to {:.2f}",
			    settings.orbit.minimumPitch, settings.orbit.maximumPitch,
			    settings.orbit.minimumDistance,
			    settings.orbit.maximumDistance));
		}

	}

	if (object.respawn && ui.CollapsingHeader("Respawn")) {
		const auto &settings = *object.respawn;
		using Axis = RespawnSettings::Axis;
		const char *axis = settings.axis == Axis::X ? "X" : settings.axis == Axis::Y ? "Y" : "Z";
		ImGui::Text("Fall Boundary: %s %.3f (%s)", axis, settings.threshold,
		            settings.whenAbove ? "above" : "below");
		if (settings.useStartPosition) {
			ui.Text("Respawn Position: Start Position");
		} else {
			ImGui::Text("Respawn Position: %.2f, %.2f, %.2f", settings.position.x,
			            settings.position.y, settings.position.z);
		}
	}
}
} // namespace

std::optional<Transform> InspectorPanel::DrawReadOnly(
    const ImGuiSystem &ui, const Scene &scene, SceneObjectId selectedObjectId,
    std::optional<std::string_view> scriptState) const {
	if (!ui.BeginWindow("Inspector")) {
		ui.EndWindow();
		return std::nullopt;
	}

	const auto *object = scene.FindObject(selectedObjectId);

	if (!object) {
		ui.Text("No object selected.");
		ui.EndWindow();
		return std::nullopt;
	}

	DrawReadOnlyIdentity(ui, scene, selectedObjectId, *object);

	const auto copied = DrawReadOnlyTransform(ui, object->transform);

	PrefabInspector{}.Draw(ui, scene, selectedObjectId, false);

	DrawReadOnlyMesh(ui, *object);

	DrawReadOnlyCollider(ui, *object);

	UIInspector{}.DrawReadOnly(ui, *object);
	RigidBodyInspector{}.DrawReadOnly(ui, *object);
	scriptInspector_.DrawReadOnly(ui, *object, scriptState);
	audioInspector_.DrawReadOnly(ui, *object);

	PointLightInspector{}.DrawReadOnly(ui, *object);
	SpotLightInspector{}.DrawReadOnly(ui, *object);
	DrawReadOnlyAnimationAndEffects(ui, *object);

	TriggerActionsInspector{}.DrawReadOnly(ui, scene, *object);

	DrawReadOnlyCharacterAndCamera(ui, *object);

	DrawReadOnlyFollowAndRespawn(ui, scene, *object);

	ui.EndWindow();
	return copied;
}
