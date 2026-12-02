#pragma once

#include <DirectXMath.h>

class SceneRenderer;

/// <summary>
/// Sceneビューに表示するグリッドと座標軸を管理する
/// </summary>
class SceneGrid {
  public:
	/// <summary>
	/// グリッドの線間隔と作業平面の高さ
	/// </summary>
	struct Settings {
		float spacing = 1.0f;
		float height = 0.0f;

		bool IsValid() const;

		/// <summary>
		/// 設定の値がすべて一致するか確認する
		/// </summary>
		/// <param name="other">比較する設定</param>
		/// <returns>true:一致 false:不一致</returns>
		bool operator==(const Settings &other) const = default;
	};

	static constexpr int kMaximumLinesPerAxis = 256;
	static constexpr int kMajorLineInterval = 5;
	static constexpr float kMaximumSpacing = 10000.0f;
	static constexpr float kMaximumHeight = 100000.0f;

	/// <summary>
	/// 有効なグリッド設定を反映する
	/// </summary>
	/// <param name="settings">正の線間隔と、有限で範囲内の高さ</param>
	/// <returns>true:成功 false:値が無効。現在の設定は保持する</returns>
	bool SetSettings(const Settings &settings);

	/// <summary>
	/// 現在のグリッド設定を取得する
	/// </summary>
	/// <returns>線間隔と作業平面の高さ</returns>
	Settings GetSettings() const;

	/// <summary>
	/// 今回の描画へグリッドと座標軸の線を登録する
	/// </summary>
	/// <param name="renderer">最後の更新が完了したシーン描画機能</param>
	/// <param name="cameraPosition">シーンビューのカメラ位置</param>
	/// <param name="farClip">シーンビューの遠クリップ距離</param>
	/// <returns>true:成功 false:線の登録失敗</returns>
	bool Update(SceneRenderer &renderer, const DirectX::XMFLOAT3 &cameraPosition,
	            float farClip) const;

  private:
	Settings settings_;

	DirectX::XMFLOAT4 minorColor_{0.25f, 0.25f, 0.25f, 1.0f};
	DirectX::XMFLOAT4 majorColor_{0.4f, 0.4f, 0.4f, 1.0f};

	DirectX::XMFLOAT4 xAxisColor_{0.9f, 0.25f, 0.25f, 1.0f};
	DirectX::XMFLOAT4 zAxisColor_{0.25f, 0.5f, 0.95f, 1.0f};
};
