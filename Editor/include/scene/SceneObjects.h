#pragma once

#include "scene/SceneObjectId.h"
#include <vector>

class Scene;
class EditorHistory;

namespace SceneObjects {
/// <summary>
/// 別シーンの全物体を新規IDで追加し、コピー範囲内の物体参照を付け替えて1回のUndo操作にまとめる
/// </summary>
/// <param name="source">変更しない追加元。範囲外への物体参照は解除し、元の配置を保持する</param>
/// <param name="history">追加先の編集履歴。既存のPrimary Cameraと他の物体を保持する</param>
/// <returns>元の物体IDの昇順に対応する新規ID一覧。空シーンまたは無効なデータでは空を返す</returns>
std::vector<SceneObjectId> Append(const Scene &source, EditorHistory &history);
} // namespace SceneObjects
