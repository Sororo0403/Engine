#include "particles/ParticleEmitterComponent.h"
#include "platform/windows/PathUtils.h"
#include <algorithm>
#include <cmath>
#include <tuple>

namespace {
bool InRange(float value, float minimum, float maximum) {
	return std::isfinite(value) && value >= minimum && value <= maximum;
}

bool HasValidAppearance(const ParticleEmitterComponent &emitter) {
	const auto validChannel = [](float channel) { return InRange(channel, 0, 1); };
	const auto &texture = emitter.texture;
	return InRange(emitter.sizeStart, 0, 1000) && InRange(emitter.sizeEnd, 0, 1000) &&
	       std::ranges::all_of(emitter.colorStart, validChannel) &&
	       std::ranges::all_of(emitter.colorEnd, validChannel) &&
	       (texture.empty() ||
	        (PathUtils::IsImageFile(texture) &&
	         texture.native().find(L'\0') == std::wstring::npos &&
	         (!texture.has_root_path() || texture.is_absolute())));
}

bool HasValidMotion(const ParticleEmitterComponent &emitter) {
	return InRange(emitter.speedMin, 0, 1000) &&
	       InRange(emitter.speedMax, emitter.speedMin, 1000) &&
	       InRange(emitter.radius, 0, 1000) && InRange(emitter.coneDegrees, 0, 180) &&
	       InRange(emitter.rotationSpeed, -720, 720) &&
	       InRange(emitter.gravity.x, -1000, 1000) &&
	       InRange(emitter.gravity.y, -1000, 1000) &&
	       InRange(emitter.gravity.z, -1000, 1000);
}
} // namespace

bool ParticleEmitterComponent::IsValid() const {
	return maxParticles >= 1 && maxParticles <= kMaximumParticles &&
	       burst >= 0 && burst <= kMaximumParticles &&
	       InRange(duration, .05f, 3600) && InRange(rate, 0, kMaximumRate) &&
	       InRange(lifetimeMin, .01f, kMaximumLifetime) &&
	       InRange(lifetimeMax, lifetimeMin, kMaximumLifetime) &&
	       HasValidMotion(*this) && HasValidAppearance(*this);
}

bool ParticleEmitterComponent::operator==(
    const ParticleEmitterComponent &o) const {
	const auto fields = [](const ParticleEmitterComponent &emitter) {
		return std::tie(emitter.playOnStart, emitter.loop, emitter.localSpace,
		                emitter.additive, emitter.texture, emitter.seed, emitter.maxParticles,
		                emitter.burst, emitter.duration, emitter.rate, emitter.lifetimeMin,
		                emitter.lifetimeMax, emitter.speedMin, emitter.speedMax, emitter.radius,
		                emitter.coneDegrees, emitter.sizeStart, emitter.sizeEnd,
		                emitter.rotationSpeed, emitter.gravity.x, emitter.gravity.y,
		                emitter.gravity.z, emitter.colorStart, emitter.colorEnd);
	};
	return fields(*this) == fields(o);
}
