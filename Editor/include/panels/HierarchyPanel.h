#pragma once

#include "panels/HierarchyFilter.h"
#include "scene/SceneObjectId.h"

#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

class ImGuiSystem;
class Scene;
struct SceneObject;
class EditorSelection;

/// <summary>
/// シーン上の物体の一覧・検索・選択・操作要求を管理する
/// </summary>
class HierarchyPanel {
  public:
	/// <summary>
	/// 指定物体を表示する。条件外なら絞り込みを一時解除する。選択状態は変更しない
	/// </summary>
	/// <param name="objectId">表示する物体のID。0の場合は表示要求を取り消す</param>
	void RequestReveal(SceneObjectId objectId);

	/// <summary>
	/// Hierarchyから要求する操作
	/// </summary>
	enum class Action {
		NONE,
		CREATE_EMPTY,
		DELETE_OBJECTS,
		COPY_OBJECTS,
		DUPLICATE_OBJECTS,
		RENAME_OBJECT,
		FRAME_SELECTED,
		HIDE_OBJECTS,
		SHOW_OBJECTS,
		REPARENT_OBJECTS,
	};

	/// <summary>
	/// Hierarchyの操作要求と入力状態
	/// </summary>
	struct Result {
		Action action = Action::NONE;
		// 親変更は入力時点の対象を保持し、選択変更と独立した要求として返す。
		std::vector<SceneObjectId> parentObjects;
		SceneObjectId parentId = 0;
		bool keepWorld = true;

		bool windowFocused = false;
		bool selectionChanged = false;
	};

	/// <summary>
	/// 物体の検索・一覧・操作用UIを構築する。
	/// 物体の追加・削除は実行せず、要求として返す
	/// </summary>
	/// <param name="ui">フレーム開始済みのUI</param>
	/// <param name="scene">表示対象のシーン</param>
	/// <param name="selection">Editorの選択状態</param>
	/// <param name="editable">追加・削除などの編集要求を許可するか。falseでも選択・検索・フレーミングは許可する</param>
	/// <returns>要求された操作と入力状態</returns>
	Result Draw(const ImGuiSystem &ui, const Scene &scene,
	            EditorSelection &selection, bool editable = true);

	/// <summary>
	/// 検索・表示条件・表示要求・範囲選択の基準とScene選択の除外をクリアする。選択状態は変更しない
	/// </summary>
	void Clear();

	/// <summary>
	/// 同じシーンの再読み込み後に、表示設定を保持して消えた物体の記録を除く
	/// </summary>
	void OnSceneReloaded(const Scene &scene, SceneObjectId activeId);

	/// <summary>
	/// Sceneビューのマウス選択から除く物体IDを取得する。描画やHierarchyの選択は制限しない
	/// </summary>
	/// <returns>次の選択可否変更・Clearまで有効なID一覧。削除後もUndoに備えて保持する</returns>
	std::span<const SceneObjectId> GetScenePickingDisabledIds() const;

	/// <summary>
	/// 現在の絞り込み条件に一致する物体を全て選択する
	/// </summary>
	/// <param name="scene">表示対象のシーン</param>
	/// <param name="selection">変更する選択状態</param>
	/// <returns>true:選択変更あり false:変更なし</returns>
	bool SelectAllVisible(const Scene &scene, EditorSelection &selection);

  private:
	struct RowState {
		const SceneObject *object;
		std::size_t depth;
		bool active;
	};

	struct SelectionMenuState {
		bool canDisablePicking = false;
		bool canEnablePicking = false;
		bool canHide = false;
		bool canShow = false;
	};

	void DrawFilters(const Scene &scene);
	void DrawToolbar(const ImGuiSystem &ui, const Scene &scene,
	                 const EditorSelection &selection, bool editable, Result &result);
	void AcceptParent(SceneObjectId parent, bool editable, Result &result);
	SelectionMenuState GetSelectionMenuState(const Scene &scene, const EditorSelection &selection) const;
	SelectionMenuState DrawPickingOptions(const ImGuiSystem &ui, const Scene &scene,
	                                      EditorSelection &selection, Result &result);
	void ScrollToRow(SceneObjectId id);
	void DrawRowMenu(const ImGuiSystem &ui, const Scene &scene, SceneObjectId id,
	                 EditorSelection &selection, bool editable, Result &result);
	void HandleRowSelection(SceneObjectId id, const SceneObject &object,
	                        std::span<const SceneObjectId> visibleIds, SceneObjectId keyboardFocusId,
	                        EditorSelection &selection, Result &result);
	std::string MakeRowLabel(SceneObjectId id, const SceneObject &object, std::string_view name,
	                         bool active, const EditorSelection &selection) const;
	void DrawRowNode(const std::string &label, SceneObjectId id, bool branch,
	                 const EditorSelection &selection);
	void DrawObjectRow(const ImGuiSystem &ui, const Scene &scene, SceneObjectId id,
	                   const RowState *rowState, bool filtered, bool hasChildren,
	                   std::span<const SceneObjectId> visibleIds, SceneObjectId keyboardFocusId,
	                   EditorSelection &selection, bool editable, Result &result);
	void DrawObjects(const ImGuiSystem &ui, const Scene &scene,
	                 EditorSelection &selection, bool editable, Result &result);


	std::size_t CollectVisibleTreeRows(
	    const Scene &scene, std::set<SceneObjectId> *hasChildren,
	    std::vector<RowState> *rows, std::vector<SceneObjectId> &ids) const;

	/// <summary>
	/// 絞り込み条件と並び順に沿った表示対象を作る
	/// </summary>
	/// <param name="scene">表示するシーン</param>
	/// <returns>現在の表示順の物体ID一覧</returns>
	std::vector<SceneObjectId> GetVisibleIds(
	    const Scene &scene, std::set<SceneObjectId> *hasChildren = nullptr,
	    std::vector<RowState> *rows = nullptr) const;

	/// <summary>
	/// Hierarchyに届いた移動キーを、表示順に沿って選択へ反映する
	/// </summary>
	/// <param name="visibleIds">現在の表示順の物体ID一覧</param>
	/// <param name="selection">変更する選択状態</param>
	/// <param name="focusId">キーボードで移動した項目。操作がない場合は0</param>
	/// <returns>true:選択変更あり false:変更なし、または入力対象外</returns>
	bool NavigateSelection(std::span<const SceneObjectId> visibleIds,
	                       EditorSelection &selection, SceneObjectId &focusId);

	/// <summary>
	/// 表示項目へのクリックを、修飾キーに応じて選択へ反映する
	/// </summary>
	/// <param name="objectId">クリックした物体ID</param>
	/// <param name="visibleIds">現在の表示順の物体ID一覧</param>
	/// <param name="control">Ctrlキーが押されているか</param>
	/// <param name="shift">Shiftキーが押されているか</param>
	/// <param name="selection">変更する選択状態</param>
	/// <returns>true:選択変更あり false:変更なし、または対象が表示されていない</returns>
	bool SelectObject(SceneObjectId objectId,
	                  std::span<const SceneObjectId> visibleIds, bool control,
	                  bool shift, EditorSelection &selection);

	/// <summary>
	/// 指定した物体群をSceneビューの選択対象から除外・復帰する。シーンや履歴は変更しない
	/// </summary>
	/// <param name="scene">物体の存在を確認するシーン</param>
	/// <param name="ids">対象のID。重複はまとめる</param>
	/// <param name="disabled">true:選択から除く false:選択を許可する</param>
	/// <returns>true:設定成功 false:無効・不在のIDを含む。失敗時は以前の除外を保持する</returns>
	bool SetScenePickingDisabled(const Scene &scene,
	                             std::span<const SceneObjectId> ids,
	                             bool disabled);

	/// <summary>
	/// 指定した物体がSceneビューの選択対象から除外されているか確認する
	/// </summary>
	bool IsScenePickingDisabled(SceneObjectId id) const;

	/// <summary>
	/// 一覧が絞り込み中か確認する。絞り込み中は一致した項目だけを平坦に表示する
	/// </summary>
	/// <returns>true:絞り込み中 false:親子ツリー表示</returns>
	bool IsFiltered() const;

	HierarchyFilter filter_;
	std::set<SceneObjectId> collapsed_;
	std::vector<SceneObjectId> scenePickingDisabled_;
	SceneObjectId rangeAnchorId_ = 0;
	SceneObjectId lastActiveId_ = 0;
	SceneObjectId scrollToId_ = 0;
	bool revealRequested_ = false;
};
