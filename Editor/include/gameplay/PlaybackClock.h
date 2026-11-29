#pragma once

#include <algorithm>
#include <cmath>

/// <summary>
/// 再生・一時停止・1フレーム実行のゲーム時間を管理する
/// </summary>
class PlaybackClock {
  public:
	enum class FrameAction { SKIP_INITIAL, IDLE, ADVANCE };

	struct Frame {
		FrameAction action;
		float seconds = 0;
	};

	// 停止・開始は予約済みのコマ送りを取り消す。
	void Stop() {
		state_ = State::STOPPED;
		firstFrame_ = false;
	}

	void Start(bool paused = false) {
		state_ = paused ? State::PAUSED : State::PLAYING;
		firstFrame_ = true;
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

	Frame Advance(float seconds) {
		if (!std::isfinite(seconds) || seconds < 0) {
			return {FrameAction::IDLE};
		}

		if (firstFrame_) {
			firstFrame_ = false;
			// 通常再生では初期化時間を除外する。コマ送りは固定時間で進める。
			if (state_ == State::PLAYING)
				return {FrameAction::SKIP_INITIAL};
		}

		if (state_ == State::PLAYING)
			return {FrameAction::ADVANCE, (std::min)(seconds, kMaximumFrameSeconds)};
		if (state_ == State::STEP_REQUESTED) {
			state_ = State::PAUSED;
			return {FrameAction::ADVANCE, kStepSeconds};
		}
		return {FrameAction::IDLE};
	}

	static constexpr float kStepSeconds = 1.0f / 60.0f;
	static constexpr float kMaximumFrameSeconds = 0.1f;

  private:
	enum class State { STOPPED, PLAYING, PAUSED, STEP_REQUESTED };
	State state_ = State::STOPPED;
	bool firstFrame_ = false;
};
