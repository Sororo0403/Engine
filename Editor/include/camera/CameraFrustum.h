#pragma once

#include "scene/SceneObjectId.h"

class Scene;
class SceneRenderer;

/// <summary>
/// 選択したCameraの開始時の撮影範囲をSceneビューに表示する
/// </summary>
namespace CameraFrustum {
/// <summary>
/// 有効なCameraの場合だけ、Scene描画へ撮影範囲の線を登録する
/// </summary>
/// <param name="renderer">更新済みのScene描画先</param>
/// <param name="scene">編集シーン</param>
/// <param name="id">表示する物体のID</param>
/// <param name="width">ゲームの描画幅</param>
/// <param name="height">ゲームの描画高さ</param>
/// <returns>true:登録成功または表示対象なし false:線の登録失敗</returns>
bool Update(SceneRenderer &renderer, const Scene &scene, SceneObjectId id,
            int width, int height);
} // namespace CameraFrustum
