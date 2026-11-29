#pragma once

#include <json.hpp>

class Scene;

namespace EmbeddedSceneDocument {
// プレハブや復旧ファイルに埋め込むシーンを、プロジェクト基準のパス変換をせずJSONで読み書きする。
bool Read(Scene &scene, const nlohmann::json &document);
bool Write(const Scene &scene, nlohmann::json &document);
}
