#include "history/CommandGroup.h"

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
	return Apply(scene, true);
}

bool CommandGroup::Redo(Scene &scene) const {
	return Apply(scene, false);
}

bool CommandGroup::Apply(Scene &scene, bool undo) const {
	if (commands_.empty()) {
		return true;
	}

	return scene.ApplyTransaction([this, undo](Scene &working) {
		for (std::size_t step = 0; step < commands_.size(); ++step) {
			const auto index = undo ? commands_.size() - 1 - step : step;
			const bool succeeded = std::visit(
			    [&working, undo](const auto &command) {
				    return undo ? command.Undo(working) : command.Redo(working);
			    },
			    commands_[index]);
			if (!succeeded) {
				return false;
			}
		}
		return true;
	});
}
