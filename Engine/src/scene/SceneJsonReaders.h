#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <json.hpp>
#include <stdexcept>
#include <string>

namespace SceneJsonReaders {
using Json = nlohmann::json;

/// <summary>
/// 有限な固定長のUI配列を読み込む
/// </summary>
/// <typeparam name="N">成分数</typeparam>
/// <param name="value">数値だけを持つJSON配列</param>
/// <returns>読み取った値。無効な入力は例外</returns>
template <std::size_t N> std::array<float, N> ReadArray(const Json &value) {
	if (!value.is_array() || value.size() != N)
		throw std::runtime_error("UI array dimensions are invalid.");
	std::array<float, N> result{};

	for (std::size_t i = 0; i < N; ++i) {
		if (!value.at(i).is_number())
			throw std::runtime_error("UI array needs numbers.");
		result[i] = value.at(i).get<float>();
		if (!std::isfinite(result[i]))
			throw std::runtime_error("UI number is not finite.");
	}

	return result;
}

/// <summary>
/// UIの列挙設定を対応する文字列から読み込む
/// </summary>
/// <typeparam name="Enum">読み込む列挙型</typeparam>
/// <typeparam name="N">候補数</typeparam>
/// <param name="value">文字列のJSON</param>
/// <param name="names">列挙値の順に並べた候補</param>
/// <returns>対応する列挙値。未対応の値は例外</returns>
template <class Enum, std::size_t N>
Enum ReadChoice(const Json &value,
                const std::array<const char *, N> &names) {
	const auto text = value.get<std::string>();
	const auto found = std::ranges::find_if(names, [&](const char *name) {
		return text == name;
	});
	if (found != names.end())
		return static_cast<Enum>(found - names.begin());
	throw std::runtime_error("UI choice is invalid.");
}

} // namespace SceneJsonReaders
