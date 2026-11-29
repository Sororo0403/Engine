#include "history/CommandGroup.h"
#include "ApplyHistoryRange.h"
#include "VisitHistoryObjects.h"

#include <utility>

CommandGroup::CommandGroup(std::vector<Command> commands) noexcept
    : commands_(std::move(commands)) {
}

void CommandGroup::RewriteObjects(
    const SceneAssetReferences::ObjectRewrite &rewrite) {
	for (auto &entry : commands_)
		HistoryDetail::VisitCommandObjects(entry, rewrite);
}

bool CommandGroup::Undo(Scene &scene) const {
	return Apply(scene, commands_.size(), 0);
}

bool CommandGroup::Redo(Scene &scene) const {
	return Apply(scene, 0, commands_.size());
}

bool CommandGroup::Apply(Scene &scene, std::size_t from, std::size_t to) const {
	return HistoryDetail::ApplyRangeTransaction(
	    scene, from, to,
	    [this](std::size_t index) -> const Command & { return commands_[index]; });
}
