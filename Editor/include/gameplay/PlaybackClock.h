#pragma once

#include <algorithm>
#include <cmath>
#include <utility>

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
		awaitingFirstUpdate_ = false;
	}

	void Start(bool paused = false) {
		state_ = paused ? State::PAUSED : State::PLAYING;
		awaitingFirstUpdate_ = true;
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

	Frame Advance(float elapsedSeconds) {
		if (!std::isfinite(elapsedSeconds) || elapsedSeconds < 0) {
			return {FrameAction::IDLE};
		}

		// 停止中やコマ送りでも、有効な時間を受け取れば初回更新を消化する。
		const bool firstUpdate = std::exchange(awaitingFirstUpdate_, false);
		switch (state_) {
		case State::PLAYING:
			// 通常再生の初回だけ、起動にかかった時間を除外する。
			if (firstUpdate)
				return {FrameAction::SKIP_INITIAL};
			return {FrameAction::ADVANCE, (std::min)(elapsedSeconds, kMaximumFrameSeconds)};
		case State::STEP_REQUESTED:
			state_ = State::PAUSED;
			return {FrameAction::ADVANCE, kStepSeconds};
		case State::STOPPED:
		case State::PAUSED:
			return {FrameAction::IDLE};
		}
		return {FrameAction::IDLE};
	}

	static constexpr float kStepSeconds = 1.0f / 60.0f;
	static constexpr float kMaximumFrameSeconds = 0.1f;

  private:
	enum class State { STOPPED, PLAYING, PAUSED, STEP_REQUESTED };
	State state_ = State::STOPPED;
	bool awaitingFirstUpdate_ = false;
};
