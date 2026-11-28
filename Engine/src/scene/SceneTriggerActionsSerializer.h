#pragma once

#include <json.hpp>

struct TriggerActionsComponent;

namespace SceneTriggerActionsSerializer {
nlohmann::json Write(const TriggerActionsComponent &component);
TriggerActionsComponent Read(const nlohmann::json &encoded);
} // namespace SceneTriggerActionsSerializer
