#include "history/TransformCommand.h"

#include "math/TransformUtils.h"
#include "scene/Scene.h"

TransformCommand::TransformCommand(SceneObjectId objectId,
                                   const Transform &before,
                                   const Transform &after) noexcept
    : objectId_(objectId), before_(before), after_(after) {
}

bool TransformCommand::HasChanges() const {
	return !TransformUtils::AreEqual(before_, after_);
}

bool TransformCommand::Undo(Scene &scene) const {
	return Apply(scene, after_, before_);
}

bool TransformCommand::Redo(Scene &scene) const {
	return Apply(scene, before_, after_);
}

bool TransformCommand::Apply(Scene &scene, const Transform &expected,
                             const Transform &value) const {
	SceneObject *object = scene.FindObject(objectId_);

	if (!object || !TransformUtils::AreEqual(object->transform, expected)) {
		return false;
	}

	object->transform = value;
	return true;
}
