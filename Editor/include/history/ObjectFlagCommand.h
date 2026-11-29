#pragma once

#include "scene/SceneObjectId.h"

class Scene;

/// 物体自身の有効フラグ、または Mesh Renderer の表示フラグを記録する。
class ObjectFlagCommand {
  public:
	enum class Flag { ACTIVE, MODEL_VISIBLE };

	ObjectFlagCommand(SceneObjectId id, Flag flag, bool before, bool after) noexcept;

	/// 対象が存在し、現在値が履歴と一致する場合だけ変更前へ戻す。
	bool Undo(Scene &scene) const;

	/// 対象が存在し、現在値が履歴と一致する場合だけ変更後へ進める。
	bool Redo(Scene &scene) const;

  private:
	bool Apply(Scene &scene, bool expected, bool value) const;

	SceneObjectId id_;
	Flag flag_;
	bool before_;
	bool after_;
};
