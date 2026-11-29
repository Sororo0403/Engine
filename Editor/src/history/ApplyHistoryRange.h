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

// カーソルは適用済みのコマンド数。全件を適用できた場合だけシーンを更新する。
template <class CommandAt>
bool ApplyRangeTransaction(Scene &scene, std::size_t fromCursor, std::size_t toCursor,
                           CommandAt commandAt) {
	if (fromCursor == toCursor) {
		return true;
	}
	const auto direction = toCursor < fromCursor ? Direction::UNDO : Direction::REDO;
	return scene.ApplyTransaction([&](Scene &candidate) {
		for (auto cursor = fromCursor; cursor != toCursor;
		     cursor = direction == Direction::UNDO ? cursor - 1 : cursor + 1) {
			const auto commandIndex = NextCommandIndex(cursor, direction);
			if (!ApplyCommand(candidate, commandAt(commandIndex), direction)) {
				return false;
			}
		}
		return true;
	});
}
}
