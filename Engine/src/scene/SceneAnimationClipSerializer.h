#pragma once

#include <json.hpp>

struct SceneObject;

namespace SceneAnimationClipSerializer {
void Write(nlohmann::json &item, const SceneObject &object);
void Read(const nlohmann::json &item, SceneObject &object);
} // namespace SceneAnimationClipSerializer
