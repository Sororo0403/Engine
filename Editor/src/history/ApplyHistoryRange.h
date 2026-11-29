#pragma once

#include <cstddef>
#include <variant>

class Scene;

namespace HistoryDetail {
bool ApplyCommand(Scene &scene, const auto &entry, bool undo) {
	return std::visit(
	    [&scene, undo](const auto &command) {
		    return undo ? command.Undo(scene) : command.Redo(scene);
	    },
	    entry);
}

// 履歴上の位置は、先頭から適用済みのコマンド数を表す。
template <class CommandAt>
bool ApplyRange(Scene &scene, std::size_t from, std::size_t to,
                CommandAt commandAt) {
	const bool undo = to < from;
	while (from != to) {
		const auto index = undo ? from - 1 : from;
		if (!ApplyCommand(scene, commandAt(index), undo)) {
			return false;
		}
		from = undo ? index : index + 1;
	}
	return true;
}
}
