#pragma once

#include "scene/Scene.h"
#include <cstddef>
#include <variant>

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
bool ApplyRangeTransaction(Scene &scene, std::size_t from, std::size_t to,
                           CommandAt commandAt) {
	if (from == to) {
		return true;
	}
	return scene.ApplyTransaction([&](Scene &working) {
		const bool undo = to < from;
		for (auto cursor = from; cursor != to; cursor = undo ? cursor - 1 : cursor + 1) {
			// Undoは直前に適用した操作、Redoは次の未適用の操作を使う。
			const auto commandIndex = undo ? cursor - 1 : cursor;
			if (!ApplyCommand(working, commandAt(commandIndex), undo)) {
				return false;
			}
		}
		return true;
	});
}
}
