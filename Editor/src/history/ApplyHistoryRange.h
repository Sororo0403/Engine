#pragma once

#include "scene/Scene.h"
#include <cstddef>
#include <variant>

namespace HistoryDetail {
enum class Direction { UNDO, REDO };

// カーソルは適用済みの操作数。Undoは直前、Redoは次の操作を選ぶ。
inline std::size_t NextCommandIndex(std::size_t cursor, Direction direction) {
	return direction == Direction::UNDO ? cursor - 1 : cursor;
}

bool ApplyCommand(Scene &scene, const auto &entry, Direction direction) {
	return std::visit(
	    [&scene, direction](const auto &command) {
		    return direction == Direction::UNDO ? command.Undo(scene) : command.Redo(scene);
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
		const auto direction = undo ? Direction::UNDO : Direction::REDO;
		for (auto cursor = from; cursor != to;) {
			const auto commandIndex = NextCommandIndex(cursor, direction);
			if (!ApplyCommand(working, commandAt(commandIndex), direction)) {
				return false;
			}
			// Undo後は操作の直前、Redo後は操作の直後を指す。
			cursor = undo ? commandIndex : commandIndex + 1;
		}
		return true;
	});
}
}
