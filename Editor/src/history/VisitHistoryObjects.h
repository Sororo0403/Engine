#pragma once

#include "scene/SceneAssetReferences.h"
#include <type_traits>
#include <variant>

namespace HistoryDetail {
// 読み取り時はコピーを使い、履歴の書き換え時と同じ参照をたどる。
template <class CommandVariant>
void VisitCommandObjects(CommandVariant &commandVariant,
                         const SceneAssetReferences::ObjectRewrite &visit) {
	std::visit([&](auto &command) {
		using Command = std::remove_reference_t<decltype(command)>;
		using MutableCommand = std::remove_const_t<Command>;
		if constexpr (requires(MutableCommand &value) { value.RewriteObjects(visit); }) {
			if constexpr (std::is_const_v<Command>) {
				auto copy = command;
				copy.RewriteObjects(visit);
			} else {
				command.RewriteObjects(visit);
			}
		}
	}, commandVariant);
}
}
