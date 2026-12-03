#pragma once
#include "scene/SceneAssetReferences.h"

#include "scene/SceneObject.h"
#include <optional>
#include <vector>
class Scene;

/// <summary>
/// 追加・変更・削除した物体だけを保持し、関連する階層と参照を一括して戻す
/// </summary>
class ScenePatchCommand {
  public:
	/// <summary>
	/// 変更前後の差分を保持する。シーンには反映しない
	/// </summary>
	/// <param name="before">変更前のシーン</param>
	/// <param name="after">変更後の候補シーン</param>
	ScenePatchCommand(const Scene &before, const Scene &after);

	/// <summary>候補シーンの整合性と変更した物体の保存可否を確認する</summary>
	bool ValidateResult(const Scene &scene) const;

	/// <summary>
	/// 差分があるか確認する
	/// </summary>
	/// <returns>true:差分あり false:同値</returns>
	bool HasChanges() const;

	/// <summary>
	/// 想定する物体の状態を確認し、変更前へまとめて戻す
	/// </summary>
	/// <param name="scene">編集対象</param>
	/// <returns>true:成功 false:想定値・階層・データが不一致。失敗時は全物体を保持する</returns>
	bool Undo(Scene &scene) const;

	/// <summary>
	/// 変更後の差分をまとめて適用する
	/// </summary>
	/// <param name="scene">編集対象</param>
	/// <returns>true:成功 false:想定値・階層・データが不一致。失敗時は全物体を保持する</returns>
	bool Redo(Scene &scene) const;

	/// <summary>
	/// 履歴に保持する値の素材参照を更新する
	/// </summary>
	void RewriteObjects(const SceneAssetReferences::ObjectRewrite &rewrite);

  private:
	struct Change {
		SceneObjectId id;
		// 空は、その時点では物体が存在しないことを表す。
		std::optional<SceneObject> before;
		std::optional<SceneObject> after;
	};
	using ObjectState = std::optional<SceneObject> Change::*;

	/// <summary>
	/// 変更対象の想定値を確認し、検証済みの候補だけを確定する
	/// </summary>
	/// <param name="scene">編集対象</param>
	/// <param name="expectedState">現在の物体と照合する状態</param>
	/// <param name="nextState">照合に成功した後で適用する状態</param>
	/// <returns>true:確定成功 false:不一致または検証失敗</returns>
	bool Apply(Scene &scene, ObjectState expectedState, ObjectState nextState) const;
	std::vector<Change> changes_;
};
