#pragma once

#include "scene/Scene.h"
#include <algorithm>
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
		for (auto cursor = from; cursor != to;) {
			const auto next = undo ? cursor - 1 : cursor + 1;
			const auto index = (std::min)(cursor, next);
			if (!ApplyCommand(working, commandAt(index), undo)) {
				return false;
			}
			cursor = next;
		}
		return true;
	});
}
}
