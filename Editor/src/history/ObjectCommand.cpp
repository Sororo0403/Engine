#include "history/ObjectCommand.h"

#include "scene/Scene.h"

#include <utility>

ObjectCommand::ObjectCommand(SceneObjectId objectId, SceneObject object,
                             Kind kind) noexcept
    : objectId_(objectId), object_(std::move(object)), kind_(kind) {
}

bool ObjectCommand::Undo(Scene &scene) const {
	return Apply(scene, kind_ == Kind::CREATE ? Kind::DELETE : Kind::CREATE);
}

bool ObjectCommand::Redo(Scene &scene) const {
	return Apply(scene, kind_);
}

bool ObjectCommand::Apply(Scene &scene, Kind operation) const {
	return operation == Kind::CREATE ? scene.RestoreObject(objectId_, object_)
	                                 : Remove(scene);
}

bool ObjectCommand::Remove(Scene &scene) const {
	const SceneObject *current = scene.FindObject(objectId_);

	if (!current || !(*current == object_)) {
		return false;
	}

	return scene.DestroyObject(objectId_);
}
