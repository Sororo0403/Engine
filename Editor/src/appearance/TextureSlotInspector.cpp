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
	auto &bindings = edited.materials.slots;
	const auto index = std::ranges::lower_bound(
	    bindings, slot, {}, [](const auto &binding) { return binding.first; });
	if (index != bindings.end() && index->first == slot) {
		if (path.empty())
			bindings.erase(index);
		else
			index->second = path;
	} else if (!path.empty()) {
		bindings.insert(index, {slot, path});
	}
	return history.SetMeshRenderer(id, edited);
}
} // namespace

bool TextureSlotInspector::DrawMaterialSlot(SceneObjectId id, std::uint32_t slot,
                                            SceneObject &object, EditorHistory &history,
                                            AssetDatabase &assets) {
	const auto &slots = object.meshRenderer->materials.slots;
	const auto found = std::ranges::lower_bound(slots, slot, {}, [](const auto &binding) { return binding.first; });
	const auto assigned = found != slots.end() && found->first == slot
	                          ? found->second : std::filesystem::path{};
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
	const auto &materials = assets.GetMaterials();
	if (!assigned.empty() || !materials.empty()) {
		const auto label = assigned.empty() ? "Model Default" : PathUtils::ToUtf8(assigned);
		if (ImGui::BeginCombo("Material Asset", label.c_str())) {
			if (ImGui::Selectable("Model Default", assigned.empty()))
				changed |= assign({});
			for (const auto &path : materials) {
				const auto name = PathUtils::ToUtf8(path);
				if (ImGui::Selectable(name.c_str(), path == assigned))
					changed |= assign(path);
			}
			ImGui::EndCombo();
		}
	}

	bool create = false;
	bool edit = false;
	const bool canCreate = !assets.GetRootDirectory().empty();
	if (assigned.empty()) {
		create = canCreate && ImGui::SmallButton("New Material...");
	} else {
		edit = ImGui::SmallButton("Edit Material...");
		if (canCreate) {
			ImGui::SetItemTooltip("Right-click to create a new material for this slot.");
			if (ImGui::BeginPopupContextItem("MaterialActions")) {
				create = ImGui::MenuItem("New Material...");
				ImGui::EndPopup();
			}
		}
	}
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

	if (!ImGui::BeginPopupModal("Material", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
		return changed;

	const bool creating = editingMaterial_.empty();
	if (creating)
		ImGui::InputText("Name", &materialName_);
	else
		ImGui::TextUnformatted(PathUtils::ToUtf8(editingMaterial_).c_str());
	auto &data = materialDraft_.data;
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

	const auto materialDirectory = [&] {
		return creating ? PathUtils::ResolveFromExecutable(assets.GetRootDirectory())
		                : PathUtils::ResolveFromExecutable(editingMaterial_).parent_path();
	};
	const auto &texture = materialDraft_.baseColorTexture;
	const auto &textures = assets.GetTextures();
	const auto textureLabel = texture.empty() ? "White" : PathUtils::ToUtf8(texture);
	if ((!texture.empty() || !textures.empty()) &&
	    ImGui::BeginCombo("Base Color Texture", textureLabel.c_str())) {
		const auto directory = materialDirectory();
		if (ImGui::Selectable("White", texture.empty()))
			materialDraft_.baseColorTexture.clear();
		for (const auto &path : textures) {
			const auto relative = PathUtils::ResolveFromExecutable(path).lexically_relative(directory);
			if (relative.empty()) {
				continue;
			}
			const auto name = PathUtils::ToUtf8(path);
			if (ImGui::Selectable(name.c_str(), relative == texture))
				materialDraft_.baseColorTexture = relative;
		}
		ImGui::EndCombo();
	}

	if (ImGui::Button(creating ? "Create and Assign" : "Save Shared Material")) {
		try {
			auto path = editingMaterial_;
			if (creating) {
				auto name = PathUtils::FromUtf8(materialName_);
				if (!MaterialSerializer::IsPath(name))
					name += L".material.json";
				if (materialName_.empty() || !PathUtils::IsValidFileName(name))
					throw std::invalid_argument("Enter a valid material name.");
				path = materialDirectory() / name;
			}
			if (MaterialSerializer::Save(path, materialDraft_, materialError_, !creating)) {
				if (creating) {
					changed |= assign(path);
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

bool TextureSlotInspector::Draw(const ImGuiSystem &ui, SceneObjectId id,
                                SceneObject &object, EditorHistory &history,
                                ModelManager &models,
                                AssetDatabase &assets, Request &request,
                                bool canPasteUv) {
	request = {};

	if (!object.meshRenderer) {
		return false;
	}

	bool changed = false;
	ImGui::PushID(std::to_string(id).c_str());
	ImGui::PushID("TextureSlots");

	const auto editRenderer = [&](const auto &draw) {
		auto edited = *object.meshRenderer;
		const bool valueChanged = draw(edited);
		const bool begin =
		    !ImGui::IsItemActivated() || history.BeginMeshRenderer(id);

		if (begin && valueChanged && edited.IsValid() &&
		    edited != *object.meshRenderer &&
		    (history.IsEditing() || history.BeginMeshRenderer(id))) {
			object.meshRenderer = std::move(edited);
			changed = true;
		}

		if (ImGui::IsItemDeactivated() && !ImGui::IsAnyItemActive()) {
			history.CommitEdit();
		}
	};

	const bool uvOpen = ImGui::TreeNode("UV");
	ImGui::SetItemTooltip("Right-click to reset, copy or paste UV settings.");
	if (ImGui::BeginPopupContextItem()) {
		if (object.meshRenderer->HasUvTransform() && ui.MenuItem("Reset UV")) {
			auto reset = *object.meshRenderer;
			reset.uvScale = MeshRendererComponent::kDefaultUvScale;
			reset.uvOffset = MeshRendererComponent::kDefaultUvOffset;
			changed |= history.SetMeshRenderer(id, reset);
		}

		if (ui.MenuItem("Copy UV", nullptr, object.meshRenderer->IsValid())) {
			request.copyUv = true;
		}

		if (canPasteUv &&
		    ui.MenuItem("Paste UV")) {
			request.pasteUv = true;
		}

		ImGui::EndPopup();
	}
	if (uvOpen) {
		editRenderer([](auto &renderer) {
			return ImGui::DragFloat2("UV Tiling", renderer.uvScale.data(), .01f);
		});
		editRenderer([](auto &renderer) {
			return ImGui::DragFloat2("UV Offset", renderer.uvOffset.data(), .01f);
		});
		ImGui::TreePop();
	}

	{
		const bool hasMesh = object.HasMesh();
		const auto model = hasMesh ? models.FindLoaded(object.mesh->modelPath)
		                           : ModelHandle{};
		const auto count = models.GetMaterialCount(model);
		for (std::size_t slot = 0; slot < count; ++slot) {
			const auto meshes = models.GetMaterialMeshCount(model, slot);
			if (meshes == 0)
				continue;
			ImGui::PushID(static_cast<int>(slot));
			const auto materialName = models.GetMaterialName(model, slot);
			ui.Text(std::format("Material: {} | Meshes: {}",
			                    materialName.empty() ? "Unnamed" : materialName, meshes));
			changed |= DrawMaterialSlot(id, static_cast<std::uint32_t>(slot),
			                            object, history, assets);
			const auto found = std::find_if(
			    object.meshRenderer->textures.slots.begin(),
			    object.meshRenderer->textures.slots.end(),
			    [slot](const auto &binding) { return binding.first == slot; });
			const bool hasOverride = found != object.meshRenderer->textures.slots.end();
			const auto &textures = assets.GetTextures();
			if (!hasOverride && textures.empty()) {
				ImGui::PopID();
				continue;
			}
			const auto preview =
			    hasOverride ? PathUtils::ToUtf8(found->second) : std::string("Inherit Texture");
			const char *label = "Texture Override";

			if (ImGui::BeginCombo(label, preview.c_str())) {
				std::optional<std::filesystem::path> newOverride;
				if (ui.Selectable("Inherit Texture", !hasOverride)) {
					newOverride.emplace();
				}

				for (const auto &path : textures) {
					const auto name = PathUtils::ToUtf8(path);

					if (ui.Selectable(name.c_str(), hasOverride && found->second == path)) {
						newOverride = path;
					}
				}

				ImGui::EndCombo();
				if (newOverride) {
					changed |= history.SetTexturePath(
					    id, static_cast<std::uint32_t>(slot), *newOverride);
				}
			} else if (hasOverride) {
				ImGui::SetItemTooltip("Right-click to show the assigned texture in Assets.");
				if (ImGui::BeginPopupContextItem("TextureOverrideActions")) {
					if (ui.MenuItem("Show Texture in Assets")) {
						request.revealTexture = found->second;
					}
					ImGui::EndPopup();
				}
			}

			ImGui::PopID();
		}

		const auto unusedSlot = [&](const auto &binding) {
			return binding.first >= count ||
			       models.GetMaterialMeshCount(model, binding.first) == 0;
		};
		const bool hasUnused =
		    (!hasMesh || model) &&
		    (std::ranges::any_of(object.meshRenderer->materials.slots, unusedSlot) ||
		     std::ranges::any_of(object.meshRenderer->textures.slots, unusedSlot));
		if (hasUnused && ImGui::TreeNode("Unused Assignments")) {
			// モデルの差し替えで使用されなくなった割り当ても、勝手に破棄しない。
			const auto drawUnused = [&](const char *kind, const auto &slots) {
				std::optional<std::uint32_t> clearSlot;
				ImGui::PushID(kind);
				for (const auto &binding : slots) {
					if (!unusedSlot(binding))
						continue;
					const auto &[slot, path] = binding;
					ImGui::PushID(static_cast<int>(slot));
					ui.Text(std::format("Unused {} slot {}: {}", kind, slot,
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
			};
			if (const auto clearMaterialSlot =
			        drawUnused("material", object.meshRenderer->materials.slots)) {
				changed |= SetMaterialPath(history, id, *object.meshRenderer,
				                           *clearMaterialSlot, {});
			}

			if (const auto clearSlot =
			        drawUnused("texture", object.meshRenderer->textures.slots)) {
				changed |= history.SetTexturePath(id, *clearSlot, {});
			}
			ImGui::TreePop();
		}
	}

	ImGui::PopID();
	ImGui::PopID();
	return changed;
}
