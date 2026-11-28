#include "history/VisibilityCommand.h"

#include "scene/Scene.h"

VisibilityCommand::VisibilityCommand(SceneObjectId objectId, bool before,
                                     bool after) noexcept
    : objectId_(objectId), before_(before), after_(after) {
}

bool VisibilityCommand::Undo(Scene &scene) const {
	return Apply(scene, after_, before_);
}

bool VisibilityCommand::Redo(Scene &scene) const {
	return Apply(scene, before_, after_);
}

bool VisibilityCommand::Apply(Scene &scene, bool expected, bool value) const {
	auto *object = scene.FindObject(objectId_);

	if (!object || !object->meshRenderer ||
	    object->meshRenderer->visible != expected) {
		return false;
	}

	object->meshRenderer->visible = value;
	return true;
}
