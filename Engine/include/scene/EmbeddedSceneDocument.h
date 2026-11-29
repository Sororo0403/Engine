#pragma once

#include <json.hpp>

class Scene;

namespace EmbeddedSceneDocument {
// プロジェクト基準のパス変換をせず、解析済みのJSONでシーンを読み書きする。
// プレハブ、復旧ファイル、配布パッケージからのインポートで使用する。
bool Read(Scene &scene, const nlohmann::json &document);
bool Write(const Scene &scene, nlohmann::json &document);
}
