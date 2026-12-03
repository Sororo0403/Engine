#include "ui/UIInspector.h"
#include "assets/AssetDragDrop.h"
#include "dialogs/FileDialog.h"
#include "graphics/ui/ImGuiSystem.h"
#include "history/EditorHistory.h"
#include "platform/windows/PathUtils.h"
#include "scene/SceneObject.h"
#include <format>
#include <imgui.h>
#include <imgui_stdlib.h>

namespace {
/// <summary>
/// 1つのUI入力欄の編集開始・変更・終了を、既存の編集履歴へ接続する
/// </summary>
/// <typeparam name="T">UIコンポーネントの型</typeparam>
/// <param name="history">編集履歴</param>
/// <param name="id">編集する物体</param>
/// <param name="current">現在のコンポーネント</param>
/// <param name="value">入力欄が変更した作業値</param>
/// <param name="edited">入力値の変化があったか</param>
/// <param name="begin">対応する連続編集の開始関数</param>
/// <returns>true:有効な値を反映 false:変更なしまたは無効</returns>
template <class T>
bool Apply(EditorHistory &history, SceneObjectId id, std::optional<T> &current,
           const T &value, bool edited,
           bool (EditorHistory::*begin)(SceneObjectId)) {
	const bool ready = !ImGui::IsItemActivated() || (history.*begin)(id);
	bool changed = false;

	if (ready && edited && current && value.IsValid() && value != *current &&
	    (history.IsEditing() || (history.*begin)(id))) {
		current = value;
		changed = true;
	}

	if (ImGui::IsItemDeactivated() && !ImGui::IsAnyItemActive())
		history.CommitEdit();
	return changed;
}

bool DrawCanvas(const ImGuiSystem &ui, SceneObjectId id, SceneObject &object,
                EditorHistory &history) {
	bool changed = false;
	auto c = *object.canvas;
	if (ui.Checkbox("Canvas Enabled", c.enabled))
		changed |= history.SetCanvas(id, c);
	if (ui.Checkbox("Draw Behind 3D", c.background))
		changed |= history.SetCanvas(id, c);
	if (ui.Checkbox("Scale With Screen", c.scaleWithScreen))
		changed |= history.SetCanvas(id, c);
	if (c.scaleWithScreen) {
		changed |= Apply(
		    history, id, object.canvas, c,
		    ImGui::DragFloat2("Reference Resolution", c.referenceSize.data(), 1,
		                      1, 16384, "%.0f", ImGuiSliderFlags_AlwaysClamp),
		    &EditorHistory::BeginCanvas);
		changed |= Apply(history, id, object.canvas, c,
		                 ImGui::SliderFloat("Match Width / Height",
		                                    &c.matchWidthOrHeight, 0, 1),
		                 &EditorHistory::BeginCanvas);
	}
	changed |=
	    Apply(history, id, object.canvas, c,
	          ImGui::DragInt("Canvas Sort Order", &c.sortOrder, 1, -10000,
	                         10000, "%d", ImGuiSliderFlags_AlwaysClamp),
	          &EditorHistory::BeginCanvas);
	return changed;
}

bool DrawRectTransform(const ImGuiSystem &ui, SceneObjectId id, SceneObject &object,
                       EditorHistory &history) {
	bool changed = false;
	auto r = *object.rectTransform;

	if (ImGui::BeginCombo("Anchor Preset", "Choose...")) {
		if (ui.Selectable("Top Left", false)) {
			r.anchorMin = r.anchorMax = r.pivot = {0, 0};
			changed |= history.SetRectTransform(id, r);
		}

		if (ui.Selectable("Center", false)) {
			r.anchorMin = r.anchorMax = r.pivot = {.5f, .5f};
			if (r.sizeDelta[0] <= 0 || r.sizeDelta[1] <= 0)
				r.sizeDelta = {240, 60};
			changed |= history.SetRectTransform(id, r);
		}

		if (ui.Selectable("Bottom Right", false)) {
			r.anchorMin = r.anchorMax = r.pivot = {1, 1};
			changed |= history.SetRectTransform(id, r);
		}

		if (ui.Selectable("Stretch", false)) {
			r.anchorMin = {0, 0};
			r.anchorMax = {1, 1};
			r.pivot = {.5f, .5f};
			r.position = {0, 0};
			r.sizeDelta = {0, 0};
			changed |= history.SetRectTransform(id, r);
		}

		ImGui::EndCombo();
	}

	if (ImGui::TreeNode("Anchor and Pivot Details")) {
		changed |=
		    Apply(history, id, object.rectTransform, r,
		          ImGui::DragFloat2("Anchor Min", r.anchorMin.data(), .01f, 0,
		                            1, "%.2f", ImGuiSliderFlags_AlwaysClamp),
		          &EditorHistory::BeginRectTransform);
		changed |=
		    Apply(history, id, object.rectTransform, r,
		          ImGui::DragFloat2("Anchor Max", r.anchorMax.data(), .01f, 0,
		                            1, "%.2f", ImGuiSliderFlags_AlwaysClamp),
		          &EditorHistory::BeginRectTransform);
		changed |=
		    Apply(history, id, object.rectTransform, r,
		          ImGui::DragFloat2("Pivot", r.pivot.data(), .01f, 0, 1, "%.2f",
		                            ImGuiSliderFlags_AlwaysClamp),
		          &EditorHistory::BeginRectTransform);
		ImGui::TreePop();
	}
	changed |= Apply(history, id, object.rectTransform, r,
	                 ImGui::DragFloat2("UI Position", r.position.data(), 1,
	                                   -100000, 100000, "%.1f",
	                                   ImGuiSliderFlags_AlwaysClamp),
	                 &EditorHistory::BeginRectTransform);
	changed |= Apply(history, id, object.rectTransform, r,
	                 ImGui::DragFloat2("UI Size Delta", r.sizeDelta.data(),
	                                   1, -100000, 100000, "%.1f",
	                                   ImGuiSliderFlags_AlwaysClamp),
	                 &EditorHistory::BeginRectTransform);
	changed |= Apply(history, id, object.rectTransform, r,
	                 ImGui::DragFloat("UI Rotation (deg)", &r.rotationDegrees,
	                                  .5f, -36000, 36000, "%.2f",
	                                  ImGuiSliderFlags_AlwaysClamp),
	                 &EditorHistory::BeginRectTransform);
	return changed;
}

bool DrawButton(const ImGuiSystem &ui, SceneObjectId id, SceneObject &object,
                EditorHistory &history) {
	bool changed = false;
	auto b = *object.button;
	if (ui.Checkbox("Button Enabled", b.enabled))
		changed |= history.SetButton(id, b);
	if (ui.Checkbox("Interactable", b.interactable))
		changed |= history.SetButton(id, b);
	if (ui.Checkbox("Button Navigation", b.navigation))
		changed |= history.SetButton(id, b);
	if (b.navigation && ui.Checkbox("Initial Selection", b.initialSelection))
		changed |= history.SetButton(id, b);
	changed |=
	    Apply(history, id, object.button, b,
	          ImGui::ColorEdit4("Normal Color", b.normalColor.data()),
	          &EditorHistory::BeginButton);
	if (ImGui::TreeNode("Button State Colors")) {
		changed |= Apply(
		    history, id, object.button, b,
		    ImGui::ColorEdit4("Highlighted Color", b.highlightedColor.data()),
		    &EditorHistory::BeginButton);
		changed |= Apply(history, id, object.button, b,
		                 ImGui::ColorEdit4("Pressed Color", b.pressedColor.data()),
		                 &EditorHistory::BeginButton);
		changed |= Apply(history, id, object.button, b,
		                 ImGui::ColorEdit4("Disabled Color", b.disabledColor.data()),
		                 &EditorHistory::BeginButton);
		ImGui::TreePop();
	}
	return changed;
}

bool DrawFont(const ImGuiSystem &ui, SceneObjectId id, SceneObject &object,
              TextComponent &t, EditorHistory &history) {
	bool changed = false;
	if (t.fontAsset.empty()) {
		changed |= Apply(history, id, object.text, t,
		                 ui.InputText("Font Family", t.fontFamily),
		                 &EditorHistory::BeginText);
	}
	static FileDialog fontPicker;
	const auto fontLabel = t.fontAsset.empty()
	                           ? std::string("Choose Font File###UIFontFile")
	                           : PathUtils::ToUtf8(t.fontAsset.filename()) + "###UIFontFile";
	if (ui.Button(fontLabel.c_str()))
		fontPicker.Show(FileDialogMode::OPEN, t.fontAsset, FileDialogFilter::FONT);
	if (!t.fontAsset.empty()) {
		ImGui::SetItemTooltip("%s\nClick to choose another font. Right-click to clear.",
		                      PathUtils::ToUtf8(t.fontAsset).c_str());
		if (ImGui::BeginPopupContextItem("FontFileActions")) {
			if (ui.MenuItem("Clear Font File")) {
				t.fontAsset.clear();
				changed |= history.SetText(id, t);
			}
			ImGui::EndPopup();
		}
	}
	if (fontPicker.Draw(ui) == FileDialogResult::ACCEPTED) {
		t.fontAsset = fontPicker.GetSelectedPath();
		changed |= history.SetText(id, t);
	}
	return changed;
}

bool DrawTextFields(const ImGuiSystem &ui, SceneObjectId id, SceneObject &object,
              EditorHistory &history) {
	bool changed = false;
	auto t = *object.text;
	if (ui.Checkbox("Text Enabled", t.enabled))
		changed |= history.SetText(id, t);
	if (ui.Checkbox("Text Raycast Target", t.raycastTarget))
		changed |= history.SetText(id, t);
	changed |= Apply(history, id, object.text, t,
	                 ImGui::InputTextMultiline("Text", &t.text, {0, 85}),
	                 &EditorHistory::BeginText);
	changed |= DrawFont(ui, id, object, t, history);
	changed |= Apply(history, id, object.text, t,
	                 ImGui::DragFloat("Font Size", &t.fontSize, .5f, 1, 512,
	                                  "%.1f", ImGuiSliderFlags_AlwaysClamp),
	                 &EditorHistory::BeginText);
	if (ui.Checkbox("Bold", t.bold))
		changed |= history.SetText(id, t);
	const char *horizontal[]{"Left", "Center", "Right"},
	    *vertical[]{"Top", "Middle", "Bottom"};
	if (ImGui::BeginCombo("Text Alignment",
	                      horizontal[static_cast<int>(t.alignment)])) {
		for (int i = 0; i < 3; ++i)
			if (ui.Selectable(horizontal[i],
			                  i == static_cast<int>(t.alignment))) {
				t.alignment = static_cast<TextComponent::Alignment>(i);
				changed |= history.SetText(id, t);
			}
		ImGui::EndCombo();
	}

	if (ImGui::BeginCombo(
	        "Vertical Alignment",
	        vertical[static_cast<int>(t.verticalAlignment)])) {
		for (int i = 0; i < 3; ++i)
			if (ui.Selectable(vertical[i],
			                  i == static_cast<int>(t.verticalAlignment))) {
				t.verticalAlignment =
				    static_cast<TextComponent::VerticalAlignment>(i);
				changed |= history.SetText(id, t);
			}
		ImGui::EndCombo();
	}
	changed |= Apply(history, id, object.text, t,
	                 ImGui::ColorEdit4("Text Color", t.color.data()),
	                 &EditorHistory::BeginText);
	return changed;
}

bool DrawImageAsset(const ImGuiSystem &ui, SceneObjectId id, ImageComponent &i,
                    EditorHistory &history, std::span<const std::filesystem::path> images) {
	bool changed = false;
	const auto preview = i.texture.empty()
	                         ? std::string("Solid Color")
	                         : PathUtils::ToUtf8(i.texture.filename());
	const bool showAssetField = !i.texture.empty() || !images.empty();
	if (showAssetField && ImGui::BeginCombo("UI Image Asset", preview.c_str())) {
		if (ui.Selectable("Solid Color", i.texture.empty())) {
			i.texture.clear();
			changed |= history.SetImage(id, i);
		}

		for (const auto &path : images)
			if (ui.Selectable(PathUtils::ToUtf8(path).c_str(),
			                  path == i.texture)) {
				i.texture = path;
				changed |= history.SetImage(id, i);
			}
		ImGui::EndCombo();
	}

	if (showAssetField) {
		if (auto path = AssetDragDrop::AcceptTarget(AssetDragDrop::Kind::TEXTURE);
		    !path.empty()) {
			i.texture = std::move(path);
			changed |= history.SetImage(id, i);
		}
	}
	return changed;
}

bool DrawImageFields(const ImGuiSystem &ui, SceneObjectId id, SceneObject &object,
               EditorHistory &history,
                std::span<const std::filesystem::path> images) {
	bool changed = false;
	auto i = *object.image;
	if (ui.Checkbox("Image Enabled", i.enabled))
		changed |= history.SetImage(id, i);
	if (ui.Checkbox("Image Raycast Target", i.raycastTarget))
		changed |= history.SetImage(id, i);
	changed |= DrawImageAsset(ui, id, i, history, images);
	if (!i.texture.empty() && ui.Checkbox("Preserve Aspect", i.preserveAspect))
		changed |= history.SetImage(id, i);
	changed |= Apply(history, id, object.image, i,
	                 ImGui::ColorEdit4("Image Color", i.color.data()),
	                 &EditorHistory::BeginImage);
	changed |=
	    Apply(history, id, object.image, i,
	          ImGui::SliderFloat("Fill Amount", &i.fillAmount, 0, 1, "%.3f",
	                             ImGuiSliderFlags_AlwaysClamp),
	          &EditorHistory::BeginImage);
	ImGui::SetItemTooltip("Right-click to choose the fill origin.");
	if (ImGui::BeginPopupContextItem("FillOrigin")) {
		ImGui::TextDisabled("Fill Origin");
		const char *origins[]{"Left", "Right", "Top", "Bottom"};
		for (int index = 0; index < IM_ARRAYSIZE(origins); ++index) {
			const auto origin = static_cast<ImageComponent::FillOrigin>(index);
			if (ImGui::MenuItem(origins[index], nullptr, i.fillOrigin == origin)) {
				i.fillOrigin = origin;
				changed |= history.SetImage(id, i);
			}
		}
		ImGui::EndPopup();
	}
	return changed;
}
} // namespace

bool UIInspector::Draw(const ImGuiSystem &ui, SceneObjectId id,
                       SceneObject &object, EditorHistory &history,
                       std::span<const std::filesystem::path> images) const {
	const auto scope = std::to_string(id);
	ImGui::PushID(scope.c_str());
	ImGui::PushID("UIInspector");
	bool changed = false;
	const auto componentHeader = [&](const char *label, const char *removeLabel,
	                                 auto removeComponent) {
		const bool open = ui.CollapsingHeader(label);
		ImGui::SetItemTooltip("Right-click for component actions.");
		ImGui::PushID(label);
		bool remove = false;
		if (ImGui::BeginPopupContextItem("ComponentActions")) {
			remove = ui.MenuItem(removeLabel);
			ImGui::EndPopup();
		}
		ImGui::PopID();
		if (remove) {
			changed |= (history.*removeComponent)(id, std::nullopt);
			return false;
		}
		return open;
	};

	if (object.canvas && componentHeader("Canvas", "Remove Canvas",
	                                   &EditorHistory::SetCanvas)) {
		changed |= DrawCanvas(ui, id, object, history);
	}

	if (object.rectTransform && componentHeader("Rect Transform", "Remove Rect Transform",
	                                   &EditorHistory::SetRectTransform)) {
		changed |= DrawRectTransform(ui, id, object, history);
	}

	if (object.button && componentHeader("UI Button", "Remove UI Button",
	                                   &EditorHistory::SetButton)) {
		changed |= DrawButton(ui, id, object, history);
	}

	if (object.text && componentHeader("UI Text", "Remove UI Text",
	                                   &EditorHistory::SetText)) {
		changed |= DrawTextFields(ui, id, object, history);
	}

	if (object.image && componentHeader("UI Image", "Remove UI Image",
	                                   &EditorHistory::SetImage)) {
		changed |= DrawImageFields(ui, id, object, history, images);
	}

	ImGui::PopID();
	ImGui::PopID();
	return changed;
}

namespace {

void DrawReadOnlyVisuals(const ImGuiSystem &ui, const SceneObject &object) {
	if (object.text && ui.CollapsingHeader("UI Text")) {
		ui.Text(object.text->enabled ? "Enabled" : "Disabled");
		ImGui::TextWrapped("%s", object.text->text.c_str());
		const auto &text = *object.text;
		const auto font = text.fontAsset.empty() ? text.fontFamily
		                                         : PathUtils::ToUtf8(text.fontAsset.filename());
		ui.Text(std::format("Font: {} / {:.1f}", font, text.fontSize));
	}

	if (object.image && ui.CollapsingHeader("UI Image")) {
		ui.Text(object.image->enabled ? "Enabled" : "Disabled");
		ui.Text(object.image->texture.empty()
		            ? "Solid Color"
		            : PathUtils::ToUtf8(object.image->texture));
		ui.Text(std::format("Fill Amount: {:.3f}", object.image->fillAmount));
	}
}

} // namespace

void UIInspector::DrawReadOnly(const ImGuiSystem &ui,
                               const SceneObject &object) const {
	if (object.canvas && ui.CollapsingHeader("Canvas")) {
		const auto &c = *object.canvas;
		ui.Text(c.enabled ? "Enabled" : "Disabled");
		ui.Text(std::format("Reference: {:.0f} x {:.0f}", c.referenceSize[0],
		                    c.referenceSize[1]));
		ui.Text(std::format("Sort Order: {}", c.sortOrder));
		ui.Text(c.background ? "Layer: Background" : "Layer: Overlay");
	}

	if (object.rectTransform && ui.CollapsingHeader("Rect Transform")) {
		const auto &r = *object.rectTransform;
		ui.Text(std::format("Position: {:.1f}, {:.1f}", r.position[0],
		                    r.position[1]));
		ui.Text(std::format("Size Delta: {:.1f}, {:.1f}", r.sizeDelta[0],
		                    r.sizeDelta[1]));
	}

	if (object.button && ui.CollapsingHeader("UI Button")) {
		ui.Text(object.button->enabled ? "Enabled" : "Disabled");
		ui.Text(object.button->interactable ? "Interactable: Yes"
		                                    : "Interactable: No");
		ui.Text(object.button->navigation ? "Navigation: Yes"
		                                  : "Navigation: No");
	}

	DrawReadOnlyVisuals(ui, object);
}
