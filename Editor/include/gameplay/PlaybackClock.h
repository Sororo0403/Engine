#pragma once

#include <algorithm>
#include <cmath>
#include <optional>

/// <summary>
/// 再生・一時停止・1フレーム実行のゲーム時間を管理する
/// </summary>
class PlaybackClock {
  public:
	// 停止・開始は予約済みのコマ送りを取り消す。
	void Stop() {
		state_ = State::STOPPED;
	}

	void Start(bool paused = false) {
		state_ = paused ? State::PAUSED : State::PLAYING;
	}

	void TogglePause() {
		if (state_ == State::STOPPED)
			return;
		state_ = IsPaused() ? State::PLAYING : State::PAUSED;
	}

	void RequestStep() {
		if (IsPaused())
			state_ = State::STEP_REQUESTED;
	}

	bool IsPaused() const {
		return state_ == State::PAUSED || state_ == State::STEP_REQUESTED;
	}

	std::optional<float> Advance(float seconds) {
		if (!std::isfinite(seconds) || seconds < 0) {
			return std::nullopt;
		}

		if (state_ == State::PLAYING)
			return (std::min)(seconds, kMaximumFrameSeconds);
		if (state_ == State::STEP_REQUESTED) {
			state_ = State::PAUSED;
			return kStepSeconds;
		}
		return std::nullopt;
	}

	static constexpr float kStepSeconds = 1.0f / 60.0f;
	static constexpr float kMaximumFrameSeconds = 0.1f;

  private:
	enum class State { STOPPED, PLAYING, PAUSED, STEP_REQUESTED };
	State state_ = State::STOPPED;
};
