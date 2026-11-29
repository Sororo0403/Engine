#pragma once
#include <json.hpp>
struct SceneObject;

namespace SceneUISerializer {
/// UIコンポーネントの値を確認する。親Canvasなどの再生条件は検査しない。
bool IsValid(const SceneObject &object);

/// <summary>
/// 検証済みのUIコンポーネントを物体のJSONへ追加する
/// </summary>
/// <param name="item">他の保存値を保持する物体JSON</param>
/// <param name="object">保存する物体</param>
void Write(nlohmann::json &item, const SceneObject &object);
/// <summary>
/// UIコンポーネントを、型と範囲を確認して読み込む
/// </summary>
/// <param name="item">物体JSON</param>
/// <param name="object">読み込み先の作業用物体</param>
/// <remarks>読み取り後にIsValidでコンポーネント設定を確認する</remarks>
void Read(const nlohmann::json &item, SceneObject &object);
} // namespace SceneUISerializer
