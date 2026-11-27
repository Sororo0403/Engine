#pragma once

#include "scene/SceneObjectId.h"
#include <string>
#include <string_view>

struct SceneObject;

/// <summary>
/// Hierarchyの名前・タグ・ID・表示状態・コンポーネントによる絞り込み条件を保持する
/// </summary>
class HierarchyFilter {
  public:
	/// <summary>
	/// 一覧に含めるコンポーネントまたはモデルの条件
	/// </summary>
	enum class Component {
		ALL,
		COLLIDER,
		CHARACTER,
		CAMERA,
		FOLLOW_CAMERA,
		RESPAWN,
		COLOR_TINT,
		MESH,
		MESH_RENDERER,
		ANIMATION_PLAYER,
		ANIMATOR,
		AUDIO_LISTENER,
		AUDIO_SOURCE,
		CANVAS,
		DIRECTIONAL_LIGHT,
		LUA_SCRIPT,
		MOTION_PATH,
		PARTICLE_EMITTER,
		POINT_LIGHT,
		PREFAB_INSTANCE,
		RECT_TRANSFORM,
		RIGID_BODY,
		SPOT_LIGHT,
		TRANSFORM_ANIMATION,
		TRIGGER_ACTIONS,
		UI_BUTTON,
		UI_IMAGE,
		UI_TEXT,
	};

	std::string text;
	bool hiddenOnly = false;
	Component component = Component::ALL;

	struct Prepared {
		enum class Search { NAME, TAG, ID };
		Search search = Search::NAME;
		std::string_view query;
		SceneObjectId requestedId = 0;
		bool hiddenOnly = false;
		Component component = Component::ALL;

		bool Matches(SceneObjectId id, const SceneObject &object) const;
	};

	/// <summary>検索文字列を解析する。結果はtextを変更するまで使用できる</summary>
	Prepared Prepare() const;

	/// <summary>
	/// 全条件を解除する。シーンと選択状態は変更しない
	/// </summary>
	void Clear() noexcept;
};
