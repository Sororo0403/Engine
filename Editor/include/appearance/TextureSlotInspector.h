#pragma once

#include "scene/SceneObjectId.h"
#include "graphics/material/MaterialAsset.h"
#include <filesystem>
#include <optional>
#include <utility>
class ImGuiSystem;
class EditorHistory;
class ModelManager;
class AssetDatabase;
struct SceneObject;

/// <summary>
/// 画像スロットの割り当てと、物体ごとのUV調整を編集するUI
/// </summary>
class TextureSlotInspector {
  public:
	/// <summary>
	/// UVの連続編集とリセット・画像の割り当てを表示し、履歴へ記録する
	/// </summary>
	/// <param name="ui">フレーム開始済みのUI</param>
	/// <param name="id">表示中の物体</param>
	/// <param name="object">変更する物体データ</param>
	/// <param name="history">UVと割り当ての編集履歴</param>
	/// <param name="models">材質スロット数を取得するモデル管理</param>
	/// <param name="assets">割り当て可能な画像の一覧</param>
	/// <param name="revealPath">画像を表示する操作があった場合だけ対象パスで置き換える</param>
	/// <returns>true:UVまたは割り当て変更あり false:変更なし、または編集要求のみ</returns>
	bool Draw(const ImGuiSystem &ui, SceneObjectId id, SceneObject &object,
	          EditorHistory &history, ModelManager &models,
	          AssetDatabase &assets, std::filesystem::path &revealPath);

  private:
	std::filesystem::path MaterialDirectory(const AssetDatabase &assets) const;
	void DrawMaterialTexture(const AssetDatabase &assets);
	std::optional<std::filesystem::path> SaveMaterialDraft(const AssetDatabase &assets);
	void OpenMaterialEditor(const std::pair<SceneObjectId, std::uint32_t> &slotKey,
	                        const std::filesystem::path &assigned, bool create);
	bool DrawMaterialSlot(SceneObjectId id, std::uint32_t slot, SceneObject &object,
	                      EditorHistory &history, AssetDatabase &assets);

	MaterialAsset materialDraft_;
	std::filesystem::path editingMaterial_;
	std::string materialName_;
	std::string materialError_;
	std::optional<std::pair<SceneObjectId, std::uint32_t>> materialLoadErrorSlot_;
};
