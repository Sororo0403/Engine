#pragma once
#include "scene/SceneAssetReferences.h"

#include "scene/Scene.h"
#include <optional>
#include <type_traits>
#include <utility>

/// <summary>
/// 独立した任意コンポーネントの追加・変更・削除を記録する
/// </summary>
/// <typeparam name="T">IsValidと等値比較を持つコンポーネントの設定型</typeparam>
/// <typeparam name="Member">SceneObject内の対応するoptionalメンバー</typeparam>
template <class T, std::optional<T> SceneObject::*Member>
class ComponentCommand {
  public:
	/// <summary>
	/// 対象と編集前後の設定を保持する
	/// </summary>
	/// <param name="id">対象ID</param>
	/// <param name="before">変更前の設定</param>
	/// <param name="after">変更後の設定</param>
	ComponentCommand(SceneObjectId id, std::optional<T> before,
	                 std::optional<T> after)
	    : id_(id), before_(std::move(before)), after_(std::move(after)) {
	}

	/// <summary>
	/// 変更の有無を確認する
	/// </summary>
	/// <returns>true:変更あり false:同値</returns>
	bool HasChanges() const {
		return before_ != after_;
	}

	/// <summary>
	/// 編集前の設定へ戻す
	/// </summary>
	/// <param name="scene">対象シーン</param>
	/// <returns>true:成功 false:対象・想定値・設定が無効</returns>
	bool Undo(Scene &scene) const {
		return Apply(scene, after_, before_);
	}

	/// <summary>
	/// 編集後の設定を再適用する
	/// </summary>
	/// <param name="scene">対象シーン</param>
	/// <returns>true:成功 false:対象・想定値・設定が無効</returns>
	bool Redo(Scene &scene) const {
		return Apply(scene, before_, after_);
	}

	/// <summary>
	/// 履歴に保持する値の素材参照を更新する
	/// </summary>
	void RewriteObjects(const SceneAssetReferences::ObjectRewrite &rewrite) {
		for (auto *value : {&before_, &after_}) {
			if (*value) {
				SceneObject object;
				(object.*Member).swap(*value);
				rewrite(object);
				(object.*Member).swap(*value);
			}
		}
	}

  private:
	/// <summary>
	/// 現在値を確認してから値を置き換える
	/// </summary>
	/// <param name="scene">対象シーン</param>
	/// <param name="expected">想定する現在値</param>
	/// <param name="value">変更する値</param>
	/// <returns>true:成功 false:不一致または無効</returns>
	bool Apply(Scene &scene, const std::optional<T> &expected,
	           const std::optional<T> &value) const {
		auto *object = scene.FindObject(id_);

		if (!object || object->*Member != expected ||
		    (value && !value->IsValid())) {
			return false;
		}

		// 材質の配列などを先にコピーし、確保失敗時に現在のコンポーネントを保持する。
		auto next = value;
		static_assert(std::is_nothrow_swappable_v<std::optional<T>>);
		(object->*Member).swap(next);
		return true;
	}

	SceneObjectId id_;
	std::optional<T> before_, after_;
};

using CameraCommand = ComponentCommand<CameraComponent, &SceneObject::camera>;

using MeshCommand = ComponentCommand<MeshComponent, &SceneObject::mesh>;
using ColliderCommand = ComponentCommand<Collider, &SceneObject::collider>;

using CharacterCommand =
    ComponentCommand<CharacterSettings, &SceneObject::character>;
using FollowCameraCommand =
    ComponentCommand<FollowCameraSettings, &SceneObject::followCamera>;
using RespawnCommand = ComponentCommand<RespawnSettings, &SceneObject::respawn>;
using AnimationClipCommand = ComponentCommand<AnimationClipComponent, &SceneObject::animationClip>;
using TriggerActionsCommand =
    ComponentCommand<TriggerActionsComponent, &SceneObject::triggerActions>;

using ColorTintCommand = ComponentCommand<ColorTint, &SceneObject::colorTint>;

using MeshRendererCommand =
    ComponentCommand<MeshRendererComponent, &SceneObject::meshRenderer>;

using PointLightCommand =
    ComponentCommand<PointLightComponent, &SceneObject::pointLight>;

using AudioSourceCommand =
    ComponentCommand<AudioSourceComponent, &SceneObject::audioSource>;
using AudioListenerCommand =
    ComponentCommand<AudioListenerComponent, &SceneObject::audioListener>;

using AnimatorCommand =
    ComponentCommand<AnimatorComponent, &SceneObject::animator>;

using ParticleEmitterCommand =
    ComponentCommand<ParticleEmitterComponent, &SceneObject::particleEmitter>;

using TransformAnimationCommand =
    ComponentCommand<TransformAnimationComponent,
                     &SceneObject::transformAnimation>;

using MotionPathCommand =
    ComponentCommand<MotionPathComponent, &SceneObject::motionPath>;

using SpotLightCommand =
    ComponentCommand<SpotLightComponent, &SceneObject::spotLight>;

using ScriptCommand = ComponentCommand<ScriptComponent, &SceneObject::script>;

using CanvasCommand = ComponentCommand<CanvasComponent, &SceneObject::canvas>;
using RectTransformCommand =
    ComponentCommand<RectTransformComponent, &SceneObject::rectTransform>;
using TextCommand = ComponentCommand<TextComponent, &SceneObject::text>;
using ImageCommand = ComponentCommand<ImageComponent, &SceneObject::image>;

using ButtonCommand = ComponentCommand<ButtonComponent, &SceneObject::button>;

using RigidBodyCommand =
    ComponentCommand<RigidBodySettings, &SceneObject::rigidBody>;
