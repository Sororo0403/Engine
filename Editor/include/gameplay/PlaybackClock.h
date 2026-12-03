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

	void Stop() {
		state_ = &state_->Stop();
		awaitingFirstUpdate_ = false;
	}

	void Start(bool paused = false) {
		state_ = &state_->Start(paused);
		awaitingFirstUpdate_ = true;
	}

	void TogglePause() { state_ = &state_->TogglePause(); }
	void RequestStep() { state_ = &state_->RequestStep(); }
	bool IsPaused() const { return state_->IsPaused(); }

	Frame Advance(float elapsedSeconds) {
		if (!std::isfinite(elapsedSeconds) || elapsedSeconds < 0)
			return {FrameAction::IDLE};

		const bool firstUpdate = std::exchange(awaitingFirstUpdate_, false);
		Frame frame{FrameAction::IDLE};
		state_ = &state_->Advance(elapsedSeconds, firstUpdate, frame);
		return frame;
	}

	static constexpr float kStepSeconds = 1.0f / 60.0f;
	static constexpr float kMaximumFrameSeconds = 0.1f;

  private:
	struct State {
		virtual ~State() = default;
		virtual const State &Start(bool paused) const;
		virtual const State &Stop() const;
		virtual const State &TogglePause() const { return *this; }
		virtual const State &RequestStep() const { return *this; }
		virtual bool IsPaused() const { return false; }
		virtual const State &Advance(float, bool, Frame &) const { return *this; }
	};

	struct PlayingState final : State {
		const State &TogglePause() const override { return paused_; }
		const State &Advance(float seconds, bool firstUpdate, Frame &frame) const override {
			frame = firstUpdate
			            ? Frame{FrameAction::SKIP_INITIAL}
			            : Frame{FrameAction::ADVANCE, (std::min)(seconds, kMaximumFrameSeconds)};
			return *this;
		}
	};

	struct PausedState : State {
		bool IsPaused() const override { return true; }
		const State &TogglePause() const override { return playing_; }
		const State &RequestStep() const override { return stepRequested_; }
	};

	struct StepRequestedState final : PausedState {
		const State &Advance(float, bool, Frame &frame) const override {
			frame = {FrameAction::ADVANCE, kStepSeconds};
			return paused_;
		}
	};

	inline static const State stopped_{};
	inline static const PlayingState playing_{};
	inline static const PausedState paused_{};
	inline static const StepRequestedState stepRequested_{};
	const State *state_ = &stopped_;
	bool awaitingFirstUpdate_ = false;
};

inline const PlaybackClock::State &PlaybackClock::State::Start(bool paused) const {
	if (paused)
		return paused_;
	return playing_;
}

inline const PlaybackClock::State &PlaybackClock::State::Stop() const {
	return stopped_;
}
