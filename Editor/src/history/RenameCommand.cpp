#include "history/RenameCommand.h"

#include "scene/Scene.h"

#include <utility>

RenameCommand::RenameCommand(SceneObjectId objectId, std::string before,
                             std::string after) noexcept
    : objectId_(objectId), before_(std::move(before)),
      after_(std::move(after)) {
}

bool RenameCommand::HasChanges() const {
	return before_ != after_;
}

bool RenameCommand::Undo(Scene &scene) const {
	return Apply(scene, after_, before_);
}

bool RenameCommand::Redo(Scene &scene) const {
	return Apply(scene, before_, after_);
}

bool RenameCommand::Apply(Scene &scene, const std::string &expected, const std::string &value) const {
	auto *object = scene.FindObject(objectId_);

	if (!object || object->name != expected) {
		return false;
	}

	// コピーに成功してから、現在の名前を置き換える
	std::string restored = value;
	object->name.swap(restored);
	return true;
}
