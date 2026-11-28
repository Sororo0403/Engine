#pragma once

#include <json.hpp>

class Scene;

namespace EmbeddedSceneDocument {
// プレハブ内のシーンにはプロジェクト基準の参照を許可しない。
bool Read(Scene &scene, const nlohmann::json &document);
bool Write(const Scene &scene, nlohmann::json &document);
}
