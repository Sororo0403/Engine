#pragma once

#include "graphics/lighting/DirectionalLightData.h"
#include <cmath>

/// <summary>
/// シーンまたはゲーム全体の環境光設定
/// </summary>
struct LightingSettings {
	float ambient = DirectionalLightsData::kDefaultAmbient;

	/// <summary>
	/// 環境光が有限かつ0から1の範囲にあるか確認する
	/// </summary>
	/// <returns>true:有効 false:範囲外または非有限</returns>
	bool IsValid() const {
		return std::isfinite(ambient) && ambient >= 0.0f && ambient <= 1.0f;
	}

	/// <summary>
	/// 編集値が全て一致するか確認する
	/// </summary>
	/// <param name="other">比較する照明</param>
	/// <returns>true:一致 false:変更あり</returns>
	bool operator==(const LightingSettings &other) const = default;
};
