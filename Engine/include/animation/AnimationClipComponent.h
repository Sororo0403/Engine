#pragma once

#include "scene/SceneObjectId.h"
#include <DirectXMath.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <utility>
#include <vector>

/// <summary>
/// シーン物体のプロパティを、秒単位のキーで指定する
/// </summary>
struct AnimationClipKey {
	float seconds = 0;
	std::array<float, 4> value{};
	bool operator==(const AnimationClipKey &) const = default;
};

struct AnimationClipTrack {
	enum class Property {
		POSITION, OPACITY, TRANSLATION, ROTATION, SCALE, SIZE_DELTA, UI_ROTATION
	};
	enum class Interpolation { LINEAR, SMOOTH, STEP, EASE_OUT_CUBIC, EASE_OUT_BACK };

	SceneObjectId target = 0;
	Property property = Property::POSITION;
	Interpolation interpolation = Interpolation::LINEAR;
	std::vector<AnimationClipKey> keys{{0, {}}, {1, {}}};

	/// <summary>
	/// 検証済みのキーを補間する。先頭と末尾の範囲外では端の値を保持する
	/// </summary>
	bool IsTransform() const {
		return property == Property::TRANSLATION || property == Property::ROTATION ||
		       property == Property::SCALE;
	}

	std::array<float, 4> Sample(double seconds) const {
		auto next = std::ranges::upper_bound(keys, seconds, {},
		                                     &AnimationClipKey::seconds);
		if (next == keys.begin())
			return keys.front().value;
		const auto &previous = *(next - 1);
		if (next == keys.end() || interpolation == Interpolation::STEP)
			return previous.value;

		float amount = static_cast<float>((seconds - previous.seconds) /
		                                  (next->seconds - previous.seconds));
		switch (interpolation) {
		case Interpolation::SMOOTH:
			amount = amount * amount * (3 - 2 * amount);
			break;
		case Interpolation::EASE_OUT_CUBIC: {
			const float remaining = 1 - amount;
			amount = 1 - remaining * remaining * remaining;
			break;
		}
		case Interpolation::EASE_OUT_BACK: {
			constexpr float overshoot = 1.70158f;
			const float remaining = amount - 1;
			amount = 1 + remaining * remaining *
			                 ((overshoot + 1) * remaining + overshoot);
			break;
		}
		default:
			break;
		}
		if (property == Property::ROTATION) {
			using namespace DirectX;
			const auto &a = previous.value;
			const auto &b = next->value;
			XMFLOAT4 value;
			XMStoreFloat4(&value, XMQuaternionNormalize(XMQuaternionSlerp(
			    XMVectorSet(a[0], a[1], a[2], a[3]),
			    XMVectorSet(b[0], b[1], b[2], b[3]), amount)));
			return {value.x, value.y, value.z, value.w};
		}
		std::array<float, 4> value;
		for (std::size_t i = 0; i < value.size(); ++i)
			value[i] = std::lerp(previous.value[i], next->value[i], amount);
		if (interpolation == Interpolation::EASE_OUT_BACK) {
			value[0] = std::clamp(value[0], -100000.f, 100000.f);
			value[1] = std::clamp(value[1], -100000.f, 100000.f);
		}
		return value;
	}

	bool operator==(const AnimationClipTrack &) const = default;
};

/// <summary>
/// TransformとUIを同じ時刻で更新し、マーカーや末尾でTrigger Actionsを発火する
/// </summary>
struct AnimationClipComponent {
	static constexpr std::size_t kMaximumTracks = 32;
	static constexpr std::size_t kMaximumKeys = 64;
	static constexpr float kMaximumSeconds = 3600;
	float duration = 1;
	bool playOnStart = false;
	bool loop = false;
	std::vector<AnimationClipTrack> tracks;
	// アセットを使うプレイヤーでは、トラックの対象枠をシーン内の物体に割り当てる。
	bool usesAsset = false;
	std::filesystem::path asset;
	std::vector<std::pair<SceneObjectId, SceneObjectId>> bindings;

	bool IsValid() const {
		if (usesAsset)
			return HasValidAssetBindings();

		if (!std::isfinite(duration) || duration <= 0 ||
		    duration > kMaximumSeconds || tracks.size() > kMaximumTracks)
			return false;

		for (std::size_t i = 0; i < tracks.size(); ++i) {
			const auto &track = tracks[i];
			if (!HasValidTrackSettings(track))
				return false;

			if (track.target != 0 &&
			    std::ranges::any_of(tracks.begin(), tracks.begin() + i,
			                        [&](const auto &earlier) {
				                        return earlier.target == track.target &&
				                               earlier.property == track.property;
			                        }))
				return false;

			if (!HasValidKeys(track, duration))
				return false;
		}

		return true;
	}

	bool operator==(const AnimationClipComponent &) const = default;

private:
	bool HasValidAssetBindings() const {
		if (!tracks.empty() || bindings.size() > kMaximumTracks ||
		    asset.native().find(L'\0') != std::wstring::npos)
			return false;

		std::array<bool, kMaximumTracks + 1> used{};
		for (const auto &[slot, target] : bindings) {
			(void)target;
			if (slot == 0 || slot > kMaximumTracks || used[slot])
				return false;
			used[slot] = true;
		}
		return true;
	}

	static bool HasValidTrackSettings(const AnimationClipTrack &track) {
		using Property = AnimationClipTrack::Property;
		using Interpolation = AnimationClipTrack::Interpolation;
		const auto property = track.property;
		const auto interpolation = track.interpolation;
		const bool validProperty = track.IsTransform() || property == Property::POSITION ||
		                           property == Property::OPACITY || property == Property::SIZE_DELTA ||
		                           property == Property::UI_ROTATION;
		const bool validInterpolation = interpolation == Interpolation::LINEAR ||
		                                interpolation == Interpolation::SMOOTH ||
		                                interpolation == Interpolation::STEP ||
		                                interpolation == Interpolation::EASE_OUT_CUBIC ||
		                                (interpolation == Interpolation::EASE_OUT_BACK &&
		                                 property == Property::POSITION);
		return validProperty && validInterpolation && !track.keys.empty() &&
		       track.keys.size() <= kMaximumKeys;
	}

	static bool HasValidKeys(const AnimationClipTrack &track, float duration) {
		float previous = -1;
		const AnimationClipKey *previousKey = nullptr;
		for (const auto &key : track.keys) {
			if (!(key.seconds >= 0 && key.seconds <= duration && key.seconds > previous) ||
			    !std::ranges::all_of(key.value, [](float value) {
				    return std::abs(value) <= 100000;
			    }) ||
			    (track.property == AnimationClipTrack::Property::OPACITY &&
			     (key.value[0] < 0 || key.value[0] > 1)) ||
			    (track.property == AnimationClipTrack::Property::UI_ROTATION &&
			     std::abs(key.value[0]) > 36000))
				return false;
			if (track.property == AnimationClipTrack::Property::ROTATION) {
				const auto &v = key.value;
				const float squared = v[0] * v[0] + v[1] * v[1] +
				                      v[2] * v[2] + v[3] * v[3];
				if (std::abs(squared - 1) > .001f)
					return false;
			}
			if (track.property == AnimationClipTrack::Property::SCALE &&
			    !HasValidScale(track.interpolation, key, previousKey))
				return false;
			previous = key.seconds;
			previousKey = &key;
		}
		return true;
	}

	static bool HasValidScale(AnimationClipTrack::Interpolation interpolation,
	                          const AnimationClipKey &key,
	                          const AnimationClipKey *previousKey) {
		for (std::size_t axis = 0; axis < 3; ++axis) {
			const auto value = key.value[axis];
			if (std::abs(value) < .001f || std::abs(value) > 1000 ||
			    (previousKey &&
			     interpolation != AnimationClipTrack::Interpolation::STEP &&
			     std::signbit(value) != std::signbit(previousKey->value[axis])))
				return false;
		}
		return true;
	}
};
