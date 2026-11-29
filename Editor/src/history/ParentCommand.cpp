#include "history/ParentCommand.h"

#include "math/TransformUtils.h"
#include "scene/Scene.h"
#include "scene/SceneHierarchy.h"

bool ParentCommand::Apply(Scene &scene, const Placement &expected,
                           const Placement &next) const {
	const auto *object = scene.FindObject(objectId_);
	if (!object || object->GetParentId() != expected.parent ||
	    !TransformUtils::AreEqual(object->transform, expected.local) ||
	    !TransformUtils::IsValid(next.local))
		return false;
	return scene.ApplyTransaction([&](Scene &working) {
		working.FindObject(objectId_)->transform = next.local;
		if (!SceneHierarchy::SetParent(working, objectId_, next.parent, false))
			return false;
		SceneHierarchy::WorldTransforms transforms;
		return SceneHierarchy::BuildWorldTransforms(working, transforms);
	});
}
ParentCommand::ParentCommand(SceneObjectId id, const Placement &before,
                             const Placement &after) noexcept
    : objectId_(id), before_(before), after_(after) {
}

bool ParentCommand::Undo(Scene &scene) const {
	return Apply(scene, after_, before_);
}

bool ParentCommand::Redo(Scene &scene) const {
	return Apply(scene, before_, after_);
}
