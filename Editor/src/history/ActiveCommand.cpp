#include "history/ActiveCommand.h"
#include "scene/Scene.h"

ActiveCommand::ActiveCommand(SceneObjectId objectId, bool before,
                             bool after) noexcept
    : objectId_(objectId), before_(before), after_(after) {
}

bool ActiveCommand::Undo(Scene &scene) const {
	return Apply(scene, after_, before_);
}

bool ActiveCommand::Redo(Scene &scene) const {
	return Apply(scene, before_, after_);
}

bool ActiveCommand::Apply(Scene &scene, bool expected, bool value) const {
	auto *object = scene.FindObject(objectId_);

	if (!object || object->active != expected) {
		return false;
	}

	object->active = value;
	return true;
}
