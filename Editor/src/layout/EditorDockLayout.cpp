#include "layout/EditorDockLayout.h"

#include "graphics/ui/ImGuiSystem.h"

#include <cstdint>

void EditorDockLayout::Draw(const ImGuiSystem &ui, bool resetLayout) const {
	static_assert(kLeftRatio > 0.0f && kRightRatio > 0.0f &&
	              kLeftRatio + kRightRatio < 1.0f);
	static_assert(kBottomRatio > 0.0f && kBottomRatio < 1.0f);

	// 識別名は保存済みのImGui設定と対応する
	const std::uint32_t dockspaceId = ui.GetDockSpaceId("EditorDockSpace");

	// 保存済みの配置がある場合は、ユーザーの変更を維持する
	if (resetLayout || !ui.HasDockNode(dockspaceId)) {
		if (!ui.ResetDockSpace(dockspaceId)) {
			return;
		}

		std::uint32_t upperId = 0;
		std::uint32_t bottomId = 0;
		ui.SplitDockNode(dockspaceId, DockDirection::DOWN, kBottomRatio,
		                 bottomId, upperId);

		std::uint32_t centerId = 0;
		std::uint32_t leftId = 0;
		ui.SplitDockNode(upperId, DockDirection::LEFT, kLeftRatio, leftId,
		                 centerId);

		std::uint32_t rightId = 0;
		// 左領域を除いた残りの幅に対する割合へ変換する
		const float rightRatio = kRightRatio / (1.0f - kLeftRatio);
		ui.SplitDockNode(centerId, DockDirection::RIGHT, rightRatio, rightId,
		                 centerId);

		ui.DockWindow("Hierarchy", leftId);
		ui.DockWindow("Scene", centerId);
		ui.DockWindow("Game", centerId);
		ui.DockWindow("Inspector", rightId);
		ui.DockWindow("Assets", bottomId);
		ui.DockWindow("History", bottomId);
		ui.DockWindow("Console", bottomId);
		ui.DockWindow("Performance", bottomId);
		ui.DockWindow("Play State", rightId);
		ui.FinishDockLayout(dockspaceId);
	}

	ui.DrawDockSpace(dockspaceId);
}
