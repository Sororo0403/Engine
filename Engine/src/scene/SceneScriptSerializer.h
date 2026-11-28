#pragma once

#include <json.hpp>

struct ScriptComponent;

namespace SceneScriptSerializer {
nlohmann::json Write(const ScriptComponent &script);
ScriptComponent Read(const nlohmann::json &value);
} // namespace SceneScriptSerializer
