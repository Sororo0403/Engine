#include "prefab/PrefabInspector.h"

#include "assets/PrefabInstances.h"
#include "graphics/ui/ImGuiSystem.h"
#include "platform/windows/PathUtils.h"
#include "scene/Scene.h"
#include <imgui.h>

PrefabInspector::Request PrefabInspector::Draw(const ImGuiSystem &ui,
                                               const Scene &scene,
                                               SceneObjectId member,
                                               bool editable, SceneObjectId soleSelection) const {
	const auto root = PrefabInstances::GetRoot(scene, member);

	if (!root) {
		return {};
	}

	Request request{Action::NONE, root};
	const bool open = ui.CollapsingHeader("Prefab Instance");
	if (editable) {
		ImGui::SetItemTooltip("Right-click for more Prefab actions.");
		if (ImGui::BeginPopupContextItem("PrefabInstanceActions")) {
			if (soleSelection != root && ui.MenuItem("Select Prefab Root")) {
				request.action = Action::SELECT_ROOT;
			}
			if (ui.MenuItem("Reveal Prefab Asset")) {
				request.action = Action::REVEAL_ASSET;
			}
			ImGui::Separator();
			if (ui.MenuItem("Revert Prefab Overrides")) {
				request.action = Action::REVERT;
			}
			if (ui.MenuItem("Unpack Prefab")) {
				request.action = Action::UNPACK;
			}
			ImGui::EndPopup();
		}
	}

	if (open) {
		const auto &link = *scene.FindObject(root)->prefabLink;
		ui.Text(PathUtils::ToUtf8(link.asset));
		if (editable) {
			if (ui.Button("Refresh from Prefab")) {
				request.action = Action::REFRESH;
			}
			if (ui.Button("Save to Prefab Asset")) {
				request.action = Action::SAVE_ASSET;
			}
		}
	}
	return request;
}
