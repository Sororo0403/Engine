#pragma once

#include <json.hpp>
#include <string>

struct GameConfig;

namespace GameConfigDocument {
/// 起動設定を検証し、成功時だけJSONを置き換える。
bool Write(const GameConfig &config, nlohmann::json &document, std::string &error);

/// 取得済みのJSONから起動設定を検証し、成功時だけ現在値を置き換える。
bool Read(GameConfig &config, const nlohmann::json &document, std::string &error);
}
