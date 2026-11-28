#pragma once

#include <algorithm>
#include <cmath>
#include <optional>

/// <summary>
/// 再生・一時停止・1フレーム実行のゲーム時間を管理する
/// </summary>
class PlaybackClock {
  public:
	// Stop and Start also discard any queued single-frame advance.
	void Stop() {
		state_ = State::STOPPED;
		stepRequested_ = false;
	}

	void Start(bool paused = false) {
		state_ = paused ? State::PAUSED : State::PLAYING;
		stepRequested_ = false;
	}

	void TogglePause() {
		if (state_ == State::STOPPED)
			return;
		state_ = IsPaused() ? State::PLAYING : State::PAUSED;
		stepRequested_ = false;
	}

	void RequestStep() {
		if (IsPaused())
			stepRequested_ = true;
	}

	bool IsPaused() const {
		return state_ == State::PAUSED;
	}

	std::optional<float> Advance(float seconds) {
		if (!std::isfinite(seconds) || seconds < 0) {
			return std::nullopt;
		}

		if (state_ == State::PLAYING)
			return (std::min)(seconds, kMaximumFrameSeconds);
		if (IsPaused() && stepRequested_) {
			stepRequested_ = false;
			return kStepSeconds;
		}
		return std::nullopt;
	}

	static constexpr float kStepSeconds = 1.0f / 60.0f;
	static constexpr float kMaximumFrameSeconds = 0.1f;

  private:
	enum class State { STOPPED, PLAYING, PAUSED };
	State state_ = State::STOPPED;
	bool stepRequested_ = false;
};
