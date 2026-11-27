#pragma once

#include "scene/SceneObjectId.h"
#include <filesystem>
#include <string>

class Scene;

/// <summary>
/// 1つの根と全子孫をPrefabアセットとして保存し、独立した物体の組として配置する
/// </summary>
class PrefabAsset {
  public:
	/// <summary>
	/// 根をワールド原点へ移した、範囲外の物体参照を持たない階層を作る
	/// </summary>
	/// <param name="source">変更しない編集シーン</param>
	/// <param name="root">保存する根。子孫も含める</param>
	/// <param name="result">成功時だけ置き換える独立した階層</param>
	/// <param name="error">成功時は空、失敗時は理由</param>
	/// <returns>true:成功 false:対象・階層・変形・参照が無効。結果と元のシーンを保持する</returns>
	static bool Capture(const Scene &source, SceneObjectId root, Scene &result,
	                    std::string &error);

	/// <summary>
	/// Captureで準備済みの階層を新しいPrefabファイルへ保存する。モデル・画像・WAVの参照は保存先基準にする
	/// </summary>
	/// <param name="source">原点を設定済みの独立したPrefab階層</param>
	/// <param name="root">保存する根</param>
	/// <param name="path">新規の.prefab.json。親フォルダは事前に作成する</param>
	/// <param name="error">成功時は空、失敗時は理由</param>
	/// <returns>true:保存成功 false:検証または保存失敗。既存ファイルは上書きしない</returns>
	static bool Save(const Scene &source, SceneObjectId root,
	                 const std::filesystem::path &path, std::string &error);
};
