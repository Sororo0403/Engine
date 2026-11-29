#pragma once

#include <DirectXMath.h>
#include <array>
#include <optional>

struct Ray;
class Scene;

/// <summary>
	/// モデルをSceneのColliderや作業平面へ配置する位置と移動量を求める
/// </summary>
class ModelPlacement {
  public:
	/// <summary>
	/// 配置先の位置と、モデルを押し出す面の外向き法線
	/// </summary>
	struct Surface {
		DirectX::XMFLOAT3 position{};
		DirectX::XMFLOAT3 normal{};
		bool onSurface = false;
		/// 法線が一軸だけを向く単位ベクトルなら、その軸を返す。
		std::optional<std::size_t> GetNormalAxis() const;
	};

	/// <summary>
	/// 最も手前のCollider面を取得する。面がなければ地面、またはレイ上の手前を使用する
	/// </summary>
	/// <param name="ray">描画範囲内の正規化されたワールド座標レイ</param>
	/// <param name="scene">配置先のColliderを持つ編集シーン。モデルの表示状態には依存しない</param>
	/// <param name="surface">成功時に設定する位置と法線。アクティブなColliderのワールド外接ボックスを使用する</param>
	/// <param name="planeHeight">Collider面がない場合の水平な作業平面の高さ。有限値</param>
	/// <returns>true:成功 false:レイまたは高さが無効。失敗時は出力を保持する</returns>
	static bool GetSurface(const Ray &ray, const Scene &scene, Surface &surface,
	                       float planeHeight);

	/// <summary>
	/// 回転なし・等倍で追加するモデルの外接ボックスを、配置先の面へ合わせる
	/// </summary>
	/// <param name="surface">取得した配置先。面なしの場合は位置をそのまま使用する</param>
	/// <param name="bounds">モデルのローカル座標の8頂点</param>
	/// <param name="translation">成功時に設定するモデルの移動成分</param>
	/// <returns>true:成功 false:値が無効、または面に接する位置を表現できない。失敗時は出力を保持する</returns>
	static bool
	GetSurfaceTranslation(const Surface &surface,
	                      const std::array<DirectX::XMFLOAT3, 8> &bounds,
	                      DirectX::XMFLOAT3 &translation);

	/// <summary>
	/// 面に接する座標を保ち、面に沿う軸をグリッドへ合わせる。
	/// </summary>
	static bool SnapAlongSurface(const Surface &surface, const DirectX::XMFLOAT3 &step,
	                             DirectX::XMFLOAT3 &position);

	/// 食い込みを拒否し、座標の大きさに応じた丸め誤差の範囲で浮きを許容する。
	static bool IsWithinContactTolerance(double distance, double coordinateScale,
	                                     float roundoffFactor);

  private:
	/// <summary>
	/// レイと地面の交点を求める。交差しない場合はレイ上の手前に配置する
	/// </summary>
	/// <param name="ray">描画範囲内の正規化されたワールド座標レイ</param>
	/// <param name="surface">成功した場合に設定する配置位置と作業平面の法線</param>
	/// <param name="planeHeight">水平な作業平面の高さ。有限値。交差しない場合は従来の手前配置を使用する</param>
	/// <returns>true:成功 false:レイまたは高さが無効。失敗時は出力を保持する</returns>
	static bool GetFallbackSurface(const Ray &ray, Surface &surface,
	                               float planeHeight);

	static constexpr float kSurfaceClearance = 0.0001f;
	static constexpr float kRoundoffFactor = 4.0f;
	static constexpr float kDefaultDistance = 3.0f;
	static constexpr float kParallelTolerance = 0.000001f;
	static constexpr float kDirectionTolerance = 0.001f;
};
