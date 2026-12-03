#include "gameplay/CharacterController.h"
#include "math/MathUtils.h"

#include "physics/CollisionWorld.h"

#include <algorithm>
#include <cmath>
#include <optional>

namespace {
using DirectX::XMFLOAT3;
constexpr float kGroundProbeDistance = 0.002f;

XMFLOAT3 Scale(const XMFLOAT3 &v, float factor) {
	return {v.x * factor, v.y * factor, v.z * factor};
}

XMFLOAT3 Add(const XMFLOAT3 &a, const XMFLOAT3 &b) {
	return {a.x + b.x, a.y + b.y, a.z + b.z};
}

float Dot(const XMFLOAT3 &a, const XMFLOAT3 &b) {
	return a.x * b.x + a.y * b.y + a.z * b.z;
}

void Translate(DirectX::XMFLOAT4X4 &matrix, const XMFLOAT3 &offset) {
	matrix._41 += offset.x;
	matrix._42 += offset.y;
	matrix._43 += offset.z;
}

std::optional<bool> ProbeGround(const CollisionWorld &world, const Collider &collider,
                                const DirectX::XMFLOAT4X4 &matrix, const XMFLOAT3 &up) {
	CollisionMoveResult contact;
	if (!world.Move(collider, matrix, Scale(up, -kGroundProbeDistance), contact, up))
		return std::nullopt;
	return contact.grounded;
}

} // namespace

std::array<DirectX::XMFLOAT3, 2> CharacterSettings::GetMovementAxes() const {
	using namespace DirectX;
	const auto up = GetUp();
	const auto normal = XMLoadFloat3(&up);
	const auto reference = std::abs(up.z) < .99f
	                           ? XMVectorSet(0, 0, 1, 0) : XMVectorSet(0, -1, 0, 0);
	const auto right = XMVector3Normalize(XMVector3Cross(normal, reference));
	std::array<XMFLOAT3, 2> result;
	XMStoreFloat3(&result[0], right);
	XMStoreFloat3(&result[1], XMVector3Cross(right, normal));
	return result;
}

DirectX::XMFLOAT3 CharacterSettings::GetUp() const {
	const auto length = std::hypot(double(gravityDirection[0]),
	                               double(gravityDirection[1]), double(gravityDirection[2]));
	if (!std::isfinite(length) || length == 0)
		return {0, 1, 0};
	return {float(-gravityDirection[0] / length), float(-gravityDirection[1] / length),
	        float(-gravityDirection[2] / length)};
}

namespace {
bool IsPositiveWithin(float value, float maximum) {
	return value > 0 && value <= maximum;
}

bool IsNonnegativeWithin(float value, float maximum) {
	return value >= 0 && value <= maximum;
}
} // namespace

bool CharacterSettings::IsValid() const {
	const auto &d = gravityDirection;
	if (!std::isfinite(d[0]) || !std::isfinite(d[1]) || !std::isfinite(d[2]) ||
	    (d[0] == 0 && d[1] == 0 && d[2] == 0))
		return false;
	return IsPositiveWithin(moveSpeed, kMaximumSpeed) &&
	       IsPositiveWithin(jumpSpeed, kMaximumSpeed) &&
	       IsPositiveWithin(gravity, kMaximumGravity) &&
	       IsPositiveWithin(terminalSpeed, kMaximumSpeed) &&
	       IsNonnegativeWithin(coyoteTime, kMaximumJumpGraceSeconds) &&
	       IsNonnegativeWithin(jumpBufferTime, kMaximumJumpGraceSeconds) &&
	       IsNonnegativeWithin(groundSnapDistance, kMaximumGroundSnapDistance) &&
	       IsNonnegativeWithin(stepHeight, kMaximumStepHeight);
}

struct CharacterController::MovementState {
	virtual ~MovementState() = default;

	virtual bool CanJump(bool grounded, double coyoteRemaining) const {
		return grounded || coyoteRemaining > 0.0;
	}

	virtual bool CanProbeGround() const { return true; }

	virtual Movement Launch() const { return Movement::RISING; }

	virtual Movement RefreshContacts(Movement current, bool grounded,
	                                 float verticalVelocity) const {
		if (verticalVelocity > 0.0f)
			return current;
		return grounded ? Movement::GROUNDED : Movement::FALLING;
	}

	virtual Movement ResolveMovement(bool grounded, float) const {
		return grounded ? Movement::GROUNDED : Movement::FALLING;
	}
};

const CharacterController::MovementState &
CharacterController::GetMovementState(Movement movement) {
	struct RisingState final : MovementState {
		bool CanProbeGround() const override { return false; }

		Movement ResolveMovement(bool grounded, float verticalVelocity) const override {
			if (!grounded && verticalVelocity > 0.0f)
				return Movement::RISING;
			return MovementState::ResolveMovement(grounded, verticalVelocity);
		}
	};

	static const MovementState standard;
	static const RisingState rising;
	if (movement == Movement::RISING)
		return rising;
	return standard;
}

bool CharacterController::IsGrounded() const {
	return movement_ == Movement::GROUNDED;
}

void CharacterController::BeginJump(float speed) {
	movement_ = GetMovementState(movement_).Launch();
	verticalVelocity_ = speed;
	coyoteRemaining_ = 0.0;
	jumpBufferRemaining_ = 0.0;
}

bool CharacterController::Initialize(const DirectX::XMFLOAT4X4 &worldMatrix,
                                     const Collider &collider,
                                     const CharacterSettings &settings,
                                     const CollisionWorld &world) {
	if (collider.isTrigger || !settings.IsValid() ||
	    !world.CanPlace(collider, worldMatrix)) {
		return false;
	}

	const bool grounded = ProbeGround(world, collider, worldMatrix, settings.GetUp())
	                          .value_or(false);

	worldMatrix_ = worldMatrix;
	collider_ = collider;
	settings_ = settings;
	verticalVelocity_ = 0.0f;
	accumulatedTime_ = 0.0;
	jumpPending_ = false;
	coyoteRemaining_ = 0.0;
	jumpBufferRemaining_ = 0.0;
	movement_ = Movement::FALLING;
	if (grounded) {
		movement_ = Movement::GROUNDED;
		coyoteRemaining_ = settings_.coyoteTime;
	}
	return true;
}

bool CharacterController::Teleport(const DirectX::XMFLOAT3 &position,
                                   const CollisionWorld &world) {
	if (movement_ == Movement::UNINITIALIZED) {
		return false;
	}

	auto matrix = worldMatrix_;
	matrix._41 = position.x;
	matrix._42 = position.y;
	matrix._43 = position.z;
	return Initialize(matrix, collider_, settings_, world);
}

bool CharacterController::Update(float deltaTime, const CharacterInput &input,
                                 const CollisionWorld &world) {
	if (movement_ == Movement::UNINITIALIZED || !std::isfinite(deltaTime) || deltaTime < 0.0f ||
	    !std::isfinite(input.moveX) || !std::isfinite(input.moveZ)) {
		return false;
	}

	auto candidate = *this;
	const auto controls = settings_.inputEnabled ? input : CharacterInput{};
	candidate.jumpPending_ |= controls.jumpPressed;
	candidate.accumulatedTime_ += (std::min)(deltaTime, kMaximumFrameSeconds);

	while (candidate.accumulatedTime_ >= kFixedStepSeconds) {
		if (!candidate.Step(controls, world)) {
			return false;
		}

		candidate.accumulatedTime_ -= kFixedStepSeconds;
	}

	*this = candidate;
	return true;
}

bool CharacterController::FindGroundObject(const CollisionWorld &world,
                                           SceneObjectId &objectId) const {
	const auto up = settings_.GetUp();
	CollisionSweepResult contact;

	if (movement_ == Movement::UNINITIALIZED || !world.CanPlace(collider_, worldMatrix_) ||
	    !world.Sweep(collider_, worldMatrix_,
	                 Scale(up, -kGroundProbeDistance), contact)) {
		return false;
	}

	objectId = Dot(contact.normal, up) > .5f ? contact.objectId : 0;
	return true;
}

bool CharacterController::TryStepUp(const CollisionWorld &world,
                                    const DirectX::XMFLOAT3 &horizontal,
                                    CollisionMoveResult &movement) const {
	const auto up = settings_.GetUp();
	if (Dot(horizontal, horizontal) == 0)
		return false;

	// 上限と同じ高さの段差でも、Sweepで接触面からわずかに離す。
	const float lift = settings_.stepHeight + float(kGroundClearance);
	auto raised = worldMatrix_;
	CollisionSweepResult hit;
	if (!world.Sweep(collider_, raised, Scale(up, lift), hit) || hit.objectId)
		return false;
	Translate(raised, Scale(up, lift));
	if (!world.Sweep(collider_, raised, horizontal, hit) || hit.objectId)
		return false;
	Translate(raised, horizontal);

	const float down = lift + kGroundProbeDistance;
	if (!world.Sweep(collider_, raised, Scale(up, -down), hit) || !hit.objectId ||
	    Dot(hit.normal, up) <= .5f)
		return false;
	const auto rise = double(lift) - double(down) * hit.fraction;
	if (rise <= kGroundClearance ||
	    rise > settings_.stepHeight + kGroundClearance)
		return false;
	const auto displacement = Add(horizontal, Scale(up, float(rise + kGroundClearance)));
	raised = worldMatrix_;
	Translate(raised, displacement);
	if (!world.CanPlace(collider_, raised))
		return false;

	movement = {displacement, true};
	return true;
}

bool CharacterController::PrepareJump(const CollisionWorld &world,
                                      const DirectX::XMFLOAT3 &up) {
	bool grounded = GetMovementState(movement_).CanProbeGround() &&
	                verticalVelocity_ <= 0.0f &&
	                ProbeGround(world, collider_, worldMatrix_, up).value_or(false);

	if (grounded) {
		coyoteRemaining_ = settings_.coyoteTime;
	} else {
		coyoteRemaining_ =
		    (std::max)(0.0, coyoteRemaining_ - kFixedStepSeconds);
	}

	if (jumpPending_) {
		jumpBufferRemaining_ = settings_.jumpBufferTime;
	}

	if ((jumpPending_ || jumpBufferRemaining_ > 0.0) &&
	    GetMovementState(movement_).CanJump(grounded, coyoteRemaining_)) {
		BeginJump(settings_.jumpSpeed);
		grounded = false;
	}
	return grounded;
}

bool CharacterController::SnapToGround(const CollisionWorld &world,
                                       const DirectX::XMFLOAT3 &up,
                                       DirectX::XMFLOAT4X4 &matrix,
                                       CollisionMoveResult &movement) const {
	// 直前まで床にいた場合だけ、移動後の位置から下方向の最初の面へ寄せる。
	// Sweepで停止位置を得るため、斜面の横方向へは滑らせない。
	const auto distance =
	    (std::max)(settings_.groundSnapDistance, kGroundProbeDistance);
	CollisionSweepResult floor;
	if (!world.Sweep(collider_, matrix, Scale(up, -distance), floor))
		return false;
	movement.grounded = floor.objectId != 0 && Dot(floor.normal, up) > .5f;

	if (movement.grounded) {
		const auto drop =
		    (std::min)(double(settings_.groundSnapDistance),
		               (std::max)(0.0, distance * floor.fraction -
		                                   kGroundClearance));
		const auto offset = Scale(up, -static_cast<float>(drop));
		Translate(matrix, offset);
	}
	return true;
}

void CharacterController::UpdateMovementState(const CollisionMoveResult &movement) {
	if (movement.grounded || movement.hitCeiling) {
		verticalVelocity_ = 0.0f;
	}

	movement_ = GetMovementState(movement_).ResolveMovement(movement.grounded, verticalVelocity_);
	if (movement.grounded) {
		coyoteRemaining_ = settings_.coyoteTime;
		// 着地時に予約入力を消費し、次の固定更新で上昇する。
		if (jumpBufferRemaining_ > 0.0 &&
		    GetMovementState(movement_).CanJump(true, coyoteRemaining_))
			BeginJump(settings_.jumpSpeed);
	}

	jumpBufferRemaining_ =
	    (std::max)(0.0, jumpBufferRemaining_ - kFixedStepSeconds);
}

bool CharacterController::Step(const CharacterInput &input,
                               const CollisionWorld &world) {
	const auto up = settings_.GetUp();
	const bool grounded = PrepareJump(world, up);

	const bool canSnap =
	    grounded && settings_.groundSnapDistance > 0;
	const float step = static_cast<float>(kFixedStepSeconds);
	jumpPending_ = false;
	verticalVelocity_ = (std::max)(-settings_.terminalSpeed,
	                               verticalVelocity_ - settings_.gravity * step);
	const double magnitude =
	    (std::max)(1.0, std::hypot(static_cast<double>(input.moveX),
	                               static_cast<double>(input.moveZ)));
	const float speed = settings_.moveSpeed * step;
	const auto [right, forward] = settings_.GetMovementAxes();
	const auto horizontal = Add(Scale(right, float(input.moveX / magnitude * speed)),
	                            Scale(forward, float(input.moveZ / magnitude * speed)));
	const auto requested = Add(horizontal, Scale(up, verticalVelocity_ * step));
	CollisionMoveResult movement;

	if (!world.Move(collider_, worldMatrix_, requested, movement, up)) {
		return false;
	}

	const bool stepped =
	    grounded && settings_.stepHeight > 0 && movement.hitWall &&
	    TryStepUp(world, horizontal, movement);
	auto matrix = worldMatrix_;
	Translate(matrix, movement.displacement);

	if (canSnap && !stepped && !SnapToGround(world, up, matrix, movement))
		return false;

	if (!world.CanPlace(collider_, matrix)) {
		return false;
	}

	worldMatrix_ = matrix;

	UpdateMovementState(movement);

	return true;
}

bool CharacterController::SynchronizeWorldMatrix(
    const DirectX::XMFLOAT4X4 &worldMatrix, const CollisionWorld &world) {
	if (movement_ == Movement::UNINITIALIZED || !world.CanPlace(collider_, worldMatrix)) {
		return false;
	}

	worldMatrix_ = worldMatrix;
	return true;
}

bool CharacterController::RefreshContacts(const CollisionWorld &world) {
	if (movement_ == Movement::UNINITIALIZED)
		return false;
	const auto grounded = ProbeGround(world, collider_, worldMatrix_, settings_.GetUp());
	if (!grounded) {
		return false;
	}

	movement_ = GetMovementState(movement_).RefreshContacts(
	    movement_, *grounded, verticalVelocity_);
	if (verticalVelocity_ <= 0.0f && *grounded)
		coyoteRemaining_ = settings_.coyoteTime;

	return true;
}

bool CharacterController::Launch(float speed) {
	if (movement_ == Movement::UNINITIALIZED || !std::isfinite(speed) || speed <= 0 ||
	    speed > CharacterSettings::kMaximumSpeed)
		return false;
	BeginJump(speed);
	jumpPending_ = false;
	return true;
}

bool CharacterController::SetSettings(const CharacterSettings &settings) {
	if (movement_ == Movement::UNINITIALIZED || !settings.IsValid())
		return false;
	settings_ = settings;
	if (!settings_.inputEnabled) {
		jumpPending_ = false;
		jumpBufferRemaining_ = 0;
	}
	return true;
}
