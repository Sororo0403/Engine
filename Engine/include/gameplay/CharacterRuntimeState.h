#pragma once

#include "scene/SceneObjectId.h"
#include <cstdint>

/// <summary>
/// キャラクターごとの確定済みの再生状態。鉛直速度は上向きを正とする毎秒の値。
/// 落下やTrigger Actionsによる復帰は今回の再生開始以降の回数を保持する
/// </summary>
struct CharacterRuntimeState {
	SceneObjectId objectId = 0;
	float verticalVelocity = 0.0f;
	bool grounded = false;
	std::uint64_t respawnCount = 0;

	// 接地中の足元のCollider。空中、または足元にColliderがない場合は0
	SceneObjectId groundObjectId = 0;
};
