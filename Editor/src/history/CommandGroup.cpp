#include "history/CommandGroup.h"
#include "ApplyHistoryRange.h"

#include "scene/Scene.h"

#include <utility>

CommandGroup::CommandGroup(std::vector<Command> commands) noexcept
    : commands_(std::move(commands)) {
}

void CommandGroup::RewriteObjects(
    const SceneAssetReferences::ObjectRewrite &rewrite) {
	for (auto &entry : commands_) {
		std::visit([&](auto &command) {
			if constexpr (requires { command.RewriteObjects(rewrite); }) {
				command.RewriteObjects(rewrite);
			}
		}, entry);
	}
}

bool CommandGroup::Undo(Scene &scene) const {
	return Apply(scene, commands_.size(), 0);
}

bool CommandGroup::Redo(Scene &scene) const {
	return Apply(scene, 0, commands_.size());
}

bool CommandGroup::Apply(Scene &scene, std::size_t from, std::size_t to) const {
	if (from == to) {
		return true;
	}

	return scene.ApplyTransaction([this, from, to](Scene &working) {
		return HistoryDetail::ApplyRange(
		    working, from, to,
		    [this](std::size_t index) -> const Command & { return commands_[index]; });
	});
}
