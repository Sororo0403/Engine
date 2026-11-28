#include "diagnostics/FrameTimingHistory.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

void FrameTimingHistory::AddSample(float seconds) {
	if (!std::isfinite(seconds) || seconds <= 0.0f) {
		return;
	}

	samples_[nextIndex_] = seconds;
	nextIndex_ = (nextIndex_ + 1) % kCapacity;
	count_ = (std::min)(count_ + 1, kCapacity);
}

void FrameTimingHistory::Clear() {
	nextIndex_ = 0;
	count_ = 0;
}

FrameTimingHistory::Summary FrameTimingHistory::GetSummary() const {
	Summary result;
	result.sampleCount = count_;

	if (count_ == 0) {
		return result;
	}

	std::array<float, kCapacity> values;
	float maximumSeconds = 0.0f;
	double durationSeconds = 0.0;
	const auto oldest = (nextIndex_ + kCapacity - count_) % kCapacity;

	for (std::size_t i = 0; i < count_; ++i) {
		const float seconds = samples_[(oldest + i) % kCapacity];
		values[i] = seconds;
		maximumSeconds = (std::max)(maximumSeconds, seconds);
		durationSeconds += seconds;
	}

	result.framesPerSecond =
	    static_cast<double>(count_) / durationSeconds;
	result.maximumMilliseconds =
	    static_cast<double>(maximumSeconds) * 1000.0;
	const std::size_t percentileIndex = (count_ * 95 + 99) / 100 - 1;
	std::nth_element(values.begin(), values.begin() + percentileIndex,
	                 values.begin() + count_);
	result.percentile95Milliseconds =
	    static_cast<double>(values[percentileIndex]) * 1000.0;
	return result;
}

float FrameTimingHistory::GetSampleSeconds(std::size_t index) const {
	if (index >= count_) {
		throw std::out_of_range("FrameTimingHistory: 記録の位置が範囲外です。");
	}

	const auto oldest = (nextIndex_ + kCapacity - count_) % kCapacity;
	return samples_[(oldest + index) % kCapacity];
}
