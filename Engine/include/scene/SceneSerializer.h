#pragma once

#include "scene/SceneObjectId.h"
#include <filesystem>
#include <map>
#include <span>
#include <string>
#include <string_view>

class Scene;
struct SceneObject;

/// <summary>
/// シーンの物体データをJSON形式で保存・読み込みする
/// </summary>
class SceneSerializer {
  public:
	/// <summary>
	/// 保存・読み込みに対応するシーン形式のバージョン
	/// </summary>
	static constexpr int kCurrentVersion = 89;

	/// <summary>
	/// シーンを検証し、ファイルへ書き込まずJSON文字列に変換する
	/// </summary>
	/// <param name="scene">変換するシーン</param>
	/// <param name="text">成功時に置き換えるJSON文字列。失敗時は保持する</param>
	/// <returns>true:成功 false:データが無効</returns>
	static bool Serialize(const Scene &scene, std::string &text);

	/// <summary>保存可能かどうかをJSON文字列を保持せず検証する</summary>
	static bool Validate(const Scene &scene);

	/// 現在のシーン設定で保存可能な場合だけ物体一覧を反映する。
	/// 親子関係の破損など、物体一覧を構築できない場合は例外を送出する。
	static bool ReplaceObjectsIfSerializable(
	    Scene &scene, std::map<SceneObjectId, SceneObject> objects);

	/// <summary>
	/// シーン全体の階層と設定を確認し、変更された物体だけJSONに変換できるか検証する
	/// </summary>
	/// <param name="scene">変更後のシーン</param>
	/// <param name="validated">変更前の検証済みシーン</param>
	/// <returns>true:有効 false:無効なデータあり</returns>
	static bool ValidateChanges(const Scene &scene, const Scene &validated);

	/// <summary>
	/// 全体の整合性を確認し、ID順の変更一覧に含まれる物体だけJSON変換を検証する
	/// </summary>
	static bool ValidateChangedObjects(const Scene &scene,
	                                   std::span<const SceneObjectId> changed);

	/// <summary>
	/// 保存先とプロジェクトを基準に、ディスクへ書き込まずシーンを変換する
	/// </summary>
	static bool SerializeForFile(const Scene &scene, std::string &text,
	                             const std::filesystem::path &filePath,
	                             const std::filesystem::path &projectRoot);

	/// <summary>
	/// JSON文字列を読み込む。プロジェクト参照がある場合はファイルの位置を基準に解決する
	/// </summary>
	/// <param name="scene">成功時に置き換えるシーン</param>
	/// <param name="text">ファイルから取得したJSON。参照する間だけ保持すればよい</param>
	/// <param name="filePath">読み込んだファイルのパス。プロジェクト参照の解決に使用する</param>
	/// <param name="projectRoot">成功時に読み込んだプロジェクトの絶対ルートを返す。指定がないシーンでは空になる</param>
	/// <param name="error">指定した場合は失敗理由を返す。成功時は空</param>
	/// <returns>true:成功 false:形式や設定が無効</returns>
	static bool Deserialize(Scene &scene, std::string_view text,
	                        const std::filesystem::path &filePath = {},
	                        std::filesystem::path *projectRoot = nullptr,
	                        std::string *error = nullptr);

	/// <summary>
	/// Audio Source・Audio Listener・Point Light・Spot Light・Trigger Actions・有効状態・親子関係・衝突レイヤー・Trigger・画像割り当て・ゲーム用コンポーネントを保存する。相対パスは実行ファイル基準
	/// </summary>
	/// <param name="scene">保存するシーン</param>
	/// <param name="filePath">保存先のファイルパス</param>
	/// <param name="projectRoot">プロジェクトの絶対ルート。保存先がその配下なら内部参照を相対パスにする</param>
	/// <param name="savedText">成功時に実際に書き込んだ内容を返す。外部変更の検出に使用する</param>
	/// <param name="overwrite">保存先に既存ファイルがある場合に置き換えるか</param>
	/// <param name="error">指定した場合は失敗理由を返す。成功時は空</param>
	/// <returns>true:成功 false:保存失敗</returns>
	static bool Save(const Scene &scene, const std::filesystem::path &filePath,
	                 const std::filesystem::path &projectRoot = {},
	                 std::string *savedText = nullptr, bool overwrite = true,
	                 std::string *error = nullptr);

	/// <summary>
	/// シーンを読み込む。失敗時は現在のシーンを保持する
	/// </summary>
	/// <param name="scene">読み込み結果を反映するシーン</param>
	/// <param name="filePath">読み込むファイルのパス。相対パスは実行ファイル基準</param>
	/// <param name="error">指定した場合は失敗理由を返す。成功時は空</param>
	/// <returns>true:成功 false:読み込み失敗</returns>
	static bool Load(Scene &scene, const std::filesystem::path &filePath,
	                 std::string *error = nullptr);
};
