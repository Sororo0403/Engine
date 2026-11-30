#include "scene/SceneObjectReferences.h"
#include "scene/SceneObject.h"
#include <algorithm>
#include <ranges>

namespace {
bool ContainsTarget(std::span<const SceneObjectId> ids,
                    SceneObjectId target) noexcept {
	return std::ranges::find(ids, target) != ids.end();
}

/// <summary>
/// 対象IDを持つ各コンポーネントを、複製・削除・コピーで共通に列挙する
/// </summary>
/// <typeparam name="T">constまたは変更可能なSceneObject</typeparam>
/// <typeparam name="F">対象IDを受け取る処理</typeparam>
/// <param name="object">列挙する物体</param>
/// <param name="visit">各対象IDに適用する処理</param>
template <class T, class F> void VisitTargets(T &object, F visit) {
	if (object.script) {
		for (auto &target : object.script->references | std::views::values) {
			visit(target);
		}
	}

	if (object.prefabLink) {
		visit(object.prefabLink->root);
	}

	if (object.animationClip) {
		for (auto &track : object.animationClip->tracks)
			visit(track.target);
		for (auto &target : object.animationClip->bindings | std::views::values) {
			visit(target);
		}
	}

	if (object.followCamera) {
		visit(object.followCamera->target);
	}

	if (object.triggerActions) {
		for (auto &action : object.triggerActions->actions) {
			if (!action.UsesTarget())
				continue;
			visit(action.target);
			visit(action.destination);
		}
	}
}

void ClearMatchingTargets(SceneObject &object, auto matches) noexcept {
	// ルートを失うと所有関係を表せないため、Prefab Link全体を外す。
	if (object.prefabLink && matches(object.prefabLink->root))
		object.prefabLink.reset();

	VisitTargets(object, [&](SceneObjectId &target) {
		if (target != 0 && matches(target))
			target = 0;
	});
}
} // namespace

void SceneObjectReferences::Remap(
    SceneObject &object, const std::map<SceneObjectId, SceneObjectId> &remap) {
	// Prefabのルートを複製するときは、所有する物体の対応表も付け替える。
	if (object.prefabLink && remap.contains(object.prefabLink->root)) {
		for (auto &current : object.prefabLink->objects | std::views::values) {
			const auto found = remap.find(current);
			current = found == remap.end() ? 0 : found->second;
		}
	}

	VisitTargets(object, [&](SceneObjectId &target) {
		if (target == 0)
			return;
		if (const auto found = remap.find(target); found != remap.end()) {
			target = found->second;
		}
	});
}

bool SceneObjectReferences::HasExternal(
    const SceneObject &object,
    std::span<const SceneObjectId> allowed) noexcept {
	bool result = false;
	VisitTargets(object, [&](SceneObjectId target) {
		result = result || (target != 0 && !ContainsTarget(allowed, target));
	});
	return result;
}

void SceneObjectReferences::ClearExternal(
    SceneObject &object, std::span<const SceneObjectId> allowed) noexcept {
	ClearMatchingTargets(object, [&](SceneObjectId target) {
		return !ContainsTarget(allowed, target);
	});
}

void SceneObjectReferences::ClearTargets(
    SceneObject &object, std::span<const SceneObjectId> removed) noexcept {
	ClearMatchingTargets(object, [&](SceneObjectId target) {
		return ContainsTarget(removed, target);
	});
}
