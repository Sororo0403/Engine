#include "appearance/TextureSlotInspector.h"
#include "assets/AssetDatabase.h"
#include "graphics/model/ModelManager.h"
#include "graphics/ui/ImGuiSystem.h"
#include "history/EditorHistory.h"
#include "platform/windows/PathUtils.h"
#include <algorithm>
#include <format>
#include <imgui.h>
#include <imgui_stdlib.h>
#include <stdexcept>
#include <utility>

namespace {
bool SetMaterialPath(EditorHistory &history, SceneObjectId id,
                     const MeshRendererComponent &renderer, std::uint32_t slot,
                     const std::filesystem::path &path) {
	auto edited = renderer;
	edited.materials.SetPath(slot, path);
	return history.SetMeshRenderer(id, std::move(edited));
}

template <class Assign>
bool DrawMaterialChooser(const AssetDatabase &assets,
                         const std::filesystem::path &assigned,
                         const Assign &assign, bool &changed) {
	bool create = false;
	const bool canCreate = !assets.GetRootDirectory().empty();
	const auto &materials = assets.GetMaterials();
	if (canCreate || !assigned.empty() || !materials.empty()) {
		const auto label = assigned.empty() ? "Model Default" : PathUtils::ToUtf8(assigned);
		if (ImGui::BeginCombo("Material Asset", label.c_str())) {
			if (!assigned.empty() && ImGui::Selectable("Model Default"))
				changed |= assign({});
			for (const auto &path : materials) {
				const auto name = PathUtils::ToUtf8(path);
				if (ImGui::Selectable(name.c_str(), path == assigned))
					changed |= assign(path);
			}
			if (canCreate) {
				if (!assigned.empty() || !materials.empty())
					ImGui::Separator();
				create = ImGui::Selectable("New Material...");
			}
			ImGui::EndCombo();
		}
	}
	return create;
}

void DrawMaterialProperties(MaterialData &data) {
	float color[]{data.baseColor.x, data.baseColor.y, data.baseColor.z, data.baseColor.w};
	if (ImGui::ColorEdit4("Base Color", color))
		data.baseColor = {color[0], color[1], color[2], color[3]};
	float scale[]{data.uvScale.x, data.uvScale.y};
	if (ImGui::DragFloat2("Tiling", scale, .01f))
		data.uvScale = {scale[0], scale[1]};
	float offset[]{data.uvOffset.x, data.uvOffset.y};
	if (ImGui::DragFloat2("Offset", offset, .01f))
		data.uvOffset = {offset[0], offset[1]};
	bool unlit = data.shadingMode == MaterialData::ShadingMode::UNLIT;
	if (ImGui::Checkbox("Unlit", &unlit))
		data.shadingMode = unlit ? MaterialData::ShadingMode::UNLIT : MaterialData::ShadingMode::LIT;
}
} // namespace

std::filesystem::path TextureSlotInspector::MaterialDirectory(const AssetDatabase &assets) const {
	return editingMaterial_.empty()
	           ? PathUtils::ResolveFromExecutable(assets.GetRootDirectory())
	           : PathUtils::ResolveFromExecutable(editingMaterial_).parent_path();
}

void TextureSlotInspector::DrawMaterialTexture(const AssetDatabase &assets) {
	const auto &texture = materialDraft_.baseColorTexture;
	const auto &textures = assets.GetTextures();
	const auto textureLabel = texture.empty() ? "White" : PathUtils::ToUtf8(texture);
	if ((!texture.empty() || !textures.empty()) &&
	    ImGui::BeginCombo("Base Color Texture", textureLabel.c_str())) {
		const auto directory = MaterialDirectory(assets);
		if (!texture.empty() && ImGui::Selectable("White"))
			materialDraft_.baseColorTexture.clear();
		for (const auto &path : textures) {
			const auto relative = PathUtils::ResolveFromExecutable(path).lexically_relative(directory);
			if (relative.empty()) {
				continue;
			}
			const auto name = PathUtils::ToUtf8(path);
			if (ImGui::Selectable(name.c_str(), relative == texture) && relative != texture)
				materialDraft_.baseColorTexture = relative;
		}
		ImGui::EndCombo();
	}
}

std::optional<std::filesystem::path>
TextureSlotInspector::SaveMaterialDraft(const AssetDatabase &assets) {
	const bool creating = editingMaterial_.empty();
	auto path = editingMaterial_;
	if (creating) {
		auto name = PathUtils::FromUtf8(materialName_);
		if (!MaterialSerializer::IsPath(name))
			name += L".material.json";
		if (materialName_.empty() || !PathUtils::IsValidFileName(name))
			throw std::invalid_argument("Enter a valid material name.");
		path = MaterialDirectory(assets) / name;
	}
	if (MaterialSerializer::Save(path, materialDraft_, materialError_, !creating))
		return path;
	return std::nullopt;
}

void TextureSlotInspector::OpenMaterialEditor(
    const std::pair<SceneObjectId, std::uint32_t> &slotKey,
    const std::filesystem::path &assigned, bool create) {
	const bool edit = !assigned.empty() && ImGui::SmallButton("Edit Material...");
	if (create) {
		materialLoadErrorSlot_.reset();
		editingMaterial_.clear();
		materialName_ = "New Material";
		materialDraft_ = {};
		materialError_.clear();
		ImGui::OpenPopup("Material");
	}
	if (edit) {
		materialLoadErrorSlot_.reset();
		editingMaterial_ = assigned;
		if (MaterialSerializer::Load(assigned, materialDraft_, materialError_))
			ImGui::OpenPopup("Material");
		else
			materialLoadErrorSlot_ = slotKey;
	}
	if (materialLoadErrorSlot_ == slotKey && assigned == editingMaterial_) {
		ImGui::TextWrapped("%s", materialError_.c_str());
	}
}

bool TextureSlotInspector::DrawMaterialSlot(SceneObjectId id, std::uint32_t slot,
                                            SceneObject &object, EditorHistory &history,
                                            AssetDatabase &assets) {
	const auto *found = object.meshRenderer->materials.FindPath(slot);
	const auto assigned = found ? *found : std::filesystem::path{};
	const auto slotKey = std::pair{id, slot};
	const auto assign = [&](const std::filesystem::path &path) {
		if (path == assigned)
			return false;
		const bool assignedMaterial =
		    SetMaterialPath(history, id, *object.meshRenderer, slot, path);
		if (assignedMaterial && materialLoadErrorSlot_ == slotKey)
			materialLoadErrorSlot_.reset();
		return assignedMaterial;
	};

	bool changed = false;
	const bool create = DrawMaterialChooser(assets, assigned, assign, changed);

	OpenMaterialEditor(slotKey, assigned, create);

	if (!ImGui::BeginPopupModal("Material", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
		return changed;

	const bool creating = editingMaterial_.empty();
	if (creating)
		ImGui::InputText("Name", &materialName_);
	else
		ImGui::TextUnformatted(PathUtils::ToUtf8(editingMaterial_).c_str());
	DrawMaterialProperties(materialDraft_.data);

	DrawMaterialTexture(assets);

	if (ImGui::Button(creating ? "Create and Assign" : "Save Shared Material")) {
		try {
			if (const auto path = SaveMaterialDraft(assets)) {
				if (creating) {
					changed |= assign(*path);
					assets.Refresh();
				}
				ImGui::CloseCurrentPopup();
			}
		} catch (const std::exception &error) {
			materialError_ = error.what();
		}
	}
	ImGui::SameLine();
	if (ImGui::Button("Cancel"))
		ImGui::CloseCurrentPopup();
	if (!materialError_.empty())
		ImGui::TextWrapped("%s", materialError_.c_str());
	ImGui::EndPopup();
	return changed;
}

namespace {
template <class Member>
bool DrawUvField(SceneObjectId id, SceneObject &object, EditorHistory &history,
                 const char *label, Member member) {
	bool changed = false;
	auto value = (*object.meshRenderer).*member;
	const bool valueChanged = ImGui::DragFloat2(label, value.data(), .01f);
	const bool begin =
	    !ImGui::IsItemActivated() || history.BeginMeshRenderer(id);

	if (begin && valueChanged && value != ((*object.meshRenderer).*member)) {
		auto edited = *object.meshRenderer;
		edited.*member = value;
		if (edited.IsValid() &&
		    (history.IsEditing() || history.BeginMeshRenderer(id))) {
			object.meshRenderer = std::move(edited);
			changed = true;
		}
	}

	if (ImGui::IsItemDeactivated() && !ImGui::IsAnyItemActive()) {
		history.CommitEdit();
	}
	return changed;
}

bool DrawUvSettings(const ImGuiSystem &ui, SceneObjectId id, SceneObject &object,
                    EditorHistory &history) {
	bool changed = false;
	const bool uvOpen = ImGui::TreeNode("UV");
	const bool canResetUv = object.meshRenderer->HasUvTransform();
	if (canResetUv)
		ImGui::SetItemTooltip("Right-click to reset UV settings.");
	if (canResetUv && ImGui::BeginPopupContextItem()) {
		if (ui.MenuItem("Reset UV")) {
			auto reset = *object.meshRenderer;
			reset.uvScale = MeshRendererComponent::kDefaultUvScale;
			reset.uvOffset = MeshRendererComponent::kDefaultUvOffset;
			changed |= history.SetMeshRenderer(id, std::move(reset));
		}

		ImGui::EndPopup();
	}
	if (uvOpen) {
		changed |= DrawUvField(id, object, history, "UV Tiling", &MeshRendererComponent::uvScale);
		changed |= DrawUvField(id, object, history, "UV Offset", &MeshRendererComponent::uvOffset);
		ImGui::TreePop();
	}
	return changed;
}

bool DrawTextureOverride(const ImGuiSystem &ui, SceneObjectId id, std::uint32_t slot,
                         const SceneObject &object, EditorHistory &history,
                         const std::vector<std::filesystem::path> &textures,
                         std::filesystem::path &revealPath) {
	bool changed = false;
	const auto *overridePath = object.meshRenderer->textures.FindPath(slot);

	if (!overridePath && textures.empty()) {
		return false;
	}
	const auto preview =
	    overridePath ? PathUtils::ToUtf8(*overridePath) : std::string("Inherit Texture");
	const char *label = "Texture Override";

	if (ImGui::BeginCombo(label, preview.c_str())) {
		std::optional<std::filesystem::path> newOverride;
		if (overridePath && ui.Selectable("Inherit Texture", false)) {
			newOverride.emplace();
		}

		for (const auto &path : textures) {
			const auto name = PathUtils::ToUtf8(path);

			const bool selected = overridePath && *overridePath == path;
			if (ui.Selectable(name.c_str(), selected) && !selected) {
				newOverride = path;
			}
		}

		ImGui::EndCombo();
		if (newOverride) {
			changed |= history.SetTexturePath(
			    id, slot, *newOverride);
		}
	} else if (overridePath) {
		ImGui::SetItemTooltip("Right-click to show the assigned texture in Assets.");
		if (ImGui::BeginPopupContextItem("TextureOverrideActions")) {
			if (ui.MenuItem("Show Texture in Assets")) {
				revealPath = *overridePath;
			}
			ImGui::EndPopup();
		}
	}
	return changed;
}

template <class Slots, class IsUnused>
std::optional<std::uint32_t> DrawUnusedSlots(const ImGuiSystem &ui, const char *kind,
                                             const Slots &slots, const IsUnused &unusedSlot) {
	std::optional<std::uint32_t> clearSlot;
	ImGui::PushID(kind);
	for (const auto &binding : slots) {
		if (!unusedSlot(binding))
			continue;
		const auto &[slot, path] = binding;
		ImGui::PushID(static_cast<int>(slot));
		ui.Text(std::format("{} slot {}: {}", kind, slot,
		                    PathUtils::ToUtf8(path)));
		ImGui::OpenPopupOnItemClick("UnusedAssignmentActions");
		ImGui::SetItemTooltip("Right-click to clear this unused assignment.");
		if (ImGui::BeginPopup("UnusedAssignmentActions")) {
			if (ui.MenuItem("Clear Assignment"))
				clearSlot = slot;
			ImGui::EndPopup();
		}
		ImGui::PopID();
	}
	ImGui::PopID();
	return clearSlot;
}

bool DrawUnusedAssignments(const ImGuiSystem &ui, SceneObjectId id,
                           const SceneObject &object, EditorHistory &history,
                           const ModelManager &models, ModelHandle model, std::size_t count,
                           bool hasMesh) {
	bool changed = false;
	const auto unusedSlot = [&](const auto &binding) {
		return binding.first >= count ||
		       !models.IsMaterialUsed(model, binding.first);
	};
	const bool hasUnused =
	    (!hasMesh || model) &&
	    (std::ranges::any_of(object.meshRenderer->materials.slots, unusedSlot) ||
	     std::ranges::any_of(object.meshRenderer->textures.slots, unusedSlot));
	if (hasUnused && ImGui::TreeNode("Unused Assignments")) {
		// モデルの差し替えで使用されなくなった割り当ても、勝手に破棄しない。
		if (const auto clearMaterialSlot =
		        DrawUnusedSlots(ui, "Material", object.meshRenderer->materials.slots, unusedSlot)) {
			changed |= SetMaterialPath(history, id, *object.meshRenderer,
			                           *clearMaterialSlot, {});
		}

		if (const auto clearSlot =
		        DrawUnusedSlots(ui, "Texture", object.meshRenderer->textures.slots, unusedSlot)) {
			changed |= history.SetTexturePath(id, *clearSlot, {});
		}
		ImGui::TreePop();
	}
	return changed;
}
} // namespace

bool TextureSlotInspector::Draw(const ImGuiSystem &ui, SceneObjectId id,
                                SceneObject &object, EditorHistory &history,
                                ModelManager &models,
                                AssetDatabase &assets,
                                std::filesystem::path &revealPath) {
	if (!object.meshRenderer) {
		return false;
	}

	bool changed = false;
	ImGui::PushID(std::to_string(id).c_str());
	ImGui::PushID("TextureSlots");

	changed |= DrawUvSettings(ui, id, object, history);

	{
		const bool hasMesh = object.HasMesh();
		const auto model = hasMesh ? models.FindLoaded(object.mesh->modelPath)
		                           : ModelHandle{};
		const auto count = models.GetMaterialCount(model);
		for (std::size_t slot = 0; slot < count; ++slot) {
			if (!models.IsMaterialUsed(model, slot))
				continue;
			ImGui::PushID(static_cast<int>(slot));
			const auto materialName = models.GetMaterialName(model, slot);
			ui.Text(std::format("Material: {}",
			                    materialName.empty() ? "Unnamed" : materialName));
			changed |= DrawMaterialSlot(id, static_cast<std::uint32_t>(slot),
			                            object, history, assets);
			changed |= DrawTextureOverride(ui, id, static_cast<std::uint32_t>(slot),
			                               object, history, assets.GetTextures(), revealPath);

			ImGui::PopID();
		}

		changed |= DrawUnusedAssignments(ui, id, object, history, models, model, count,
		                                 hasMesh);
	}

	ImGui::PopID();
	ImGui::PopID();
	return changed;
}
