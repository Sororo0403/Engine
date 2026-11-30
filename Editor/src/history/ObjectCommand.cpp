#include "history/ObjectCommand.h"

#include "scene/Scene.h"

#include <utility>

ObjectCommand::ObjectCommand(SceneObjectId objectId, SceneObject snapshot,
                             Kind kind) noexcept
    : objectId_(objectId), snapshot_(std::move(snapshot)), kind_(kind) {
}

bool ObjectCommand::Undo(Scene &scene) const {
	return Apply(scene, kind_ == Kind::CREATE ? Kind::DELETE : Kind::CREATE);
}

bool ObjectCommand::Redo(Scene &scene) const {
	return Apply(scene, kind_);
}

bool ObjectCommand::Apply(Scene &scene, Kind operation) const {
	if (operation == Kind::CREATE)
		return scene.RestoreObject(objectId_, snapshot_);

	// 履歴の記録と一致する物体だけを削除する。
	const auto *current = scene.FindObject(objectId_);
	return current && *current == snapshot_ && scene.DestroyObject(objectId_);
}
