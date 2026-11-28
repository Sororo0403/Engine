#pragma once

#include <json.hpp>

class Scene;

namespace SceneDocumentReader {
// プレハブ内のシーンにはプロジェクト基準の参照を許可しない。
bool ReadEmbedded(Scene &scene, const nlohmann::json &document);
}
