#include "scene/SceneObject.h"
#include "math/TransformUtils.h"
#include "scene/ObjectTag.h"

#include <tuple>
#include <utility>

bool SceneObject::IsValidTag(std::string_view tag) {
	return ObjectTag::IsValid(tag);
}

SceneObject::SceneObject(SceneObject object, SceneObjectId parent)
    : SceneObject(std::move(object)) {
	parentId_ = parent;
}

bool SceneObject::operator==(const SceneObject &other) const {
	return meshRenderer == other.meshRenderer && colorTint == other.colorTint &&
	       HasSameSimulationSettings(other);
}

bool SceneObject::HasSameSimulationSettings(const SceneObject &other) const {
	const auto components = [](const SceneObject &object) {
		return std::tie(
		    object.mesh, object.collider, object.rigidBody, object.character,
		    object.camera, object.followCamera, object.respawn, object.triggerActions,
		    object.pointLight, object.spotLight, object.directionalLight,
		    object.animationClip, object.audioSource, object.audioListener,
		    object.prefabLink, object.motionPath, object.transformAnimation,
		    object.animator, object.particleEmitter, object.script, object.canvas,
		    object.rectTransform, object.text, object.image, object.button);
	};

	return name == other.name && tag == other.tag && active == other.active &&
	       parentId_ == other.parentId_ &&
	       TransformUtils::AreEqual(transform, other.transform) &&
	       components(*this) == components(other);
}

bool SceneObject::CanAnimate(const AnimationClipTrack &track) const {
	if (track.IsTransform()) {
		return !transformAnimation && !motionPath && !character && !followCamera &&
		       (!rigidBody || !rigidBody->enabled || rigidBody->isKinematic);
	}

	return rectTransform &&
	       (track.property != AnimationClipTrack::Property::OPACITY || text || image);
}
