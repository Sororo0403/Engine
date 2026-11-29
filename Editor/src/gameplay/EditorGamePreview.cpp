#include "gameplay/EditorGamePreview.h"

#include "gameplay/SceneCameraUtils.h"
#include "graphics/camera/Camera.h"
#include "math/TransformUtils.h"
#include "scene/SceneActivity.h"
#include <exception>

bool EditorGamePreview::Prepare(const Scene &source, const CameraPose &fallback) {
	const auto fail = [this] {
		Reset();
		return false;
	};
	try {
		Scene resolved;
		std::string error;

		if (!SceneCameraUtils::ResolveInitialScene(source, resolved, error))
			return fail();

		const auto &objects = resolved.GetObjects();
		CameraPose pose = fallback;
		CameraSettings settings;
		bool primary = false;

		for (const auto &[id, object] : objects) {
			if (!SceneActivity::IsActive(resolved, id) || !object.camera ||
			    !object.camera->primary) {
				continue;
			}

			if (primary || !object.camera->IsValid() ||
			    !TransformUtils::IsValid(object.transform) ||
			    !SceneCameraUtils::GetWorldPose(resolved, id, pose))
				return fail();

			primary = true;
			settings = object.camera->settings;
		}

		if (!Camera::IsValidPose(pose) || !settings.IsValid())
			return fail();

		scene_.AdoptValidated(resolved);
		pose_ = pose;
		settings_ = settings;
		return true;
	} catch (const std::exception &) {
		return fail();
	}
}

void EditorGamePreview::Reset() {
	scene_.Clear();
	pose_ = {};
	settings_ = {};
}

const Scene &EditorGamePreview::GetScene() const {
	return scene_;
}

const CameraPose &EditorGamePreview::GetPose() const {
	return pose_;
}

const CameraSettings &EditorGamePreview::GetSettings() const {
	return settings_;
}
