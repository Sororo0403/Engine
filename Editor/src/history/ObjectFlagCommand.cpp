#include "history/ObjectFlagCommand.h"

#include "scene/Scene.h"

ObjectFlagCommand::ObjectFlagCommand(SceneObjectId id, Flag flag,
                                     bool before, bool after) noexcept
    : id_(id), flag_(flag), before_(before), after_(after) {
}

bool ObjectFlagCommand::Undo(Scene &scene) const {
	return Apply(scene, after_, before_);
}

bool ObjectFlagCommand::Redo(Scene &scene) const {
	return Apply(scene, before_, after_);
}

bool ObjectFlagCommand::Apply(Scene &scene, bool expected, bool value) const {
	auto *object = scene.FindObject(id_);
	if (!object)
		return false;

	bool *current = &object->active;
	if (flag_ == Flag::MODEL_VISIBLE) {
		if (!object->meshRenderer)
			return false;
		current = &object->meshRenderer->visible;
	}

	if (*current != expected)
		return false;
	*current = value;
	return true;
}
