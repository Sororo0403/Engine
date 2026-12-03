#include "graphics/render/RenderWorld.h"
#include "graphics/material/Material.h"
#include "core/Logger.h"
#include "graphics/lighting/DirectionalLight.h"
#include "graphics/lighting/PointLights.h"
#include "graphics/lighting/SpotLights.h"
#include "graphics/camera/Camera.h"
#include "graphics/camera/ShadowCamera.h"
#include "graphics/material/Material.h"
#include "graphics/mesh/MeshInstance.h"
#include "graphics/model/Model.h"
#include "graphics/model/ModelInstance.h"
#include "graphics/render/D3D12Graphics.h"
#include "graphics/render/DebugLineBatch.h"
#include "graphics/render/DebugLineRenderer.h"
#include "graphics/render/MeshRenderer.h"
#include "graphics/render/ShadowMap.h"
#include "math/MathUtils.h"
#include "math/Ray.h"
#include "math/TransformUtils.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <exception>
#include <format>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {

/// <summary>
/// ワールドを識別する番号を発行する。メインスレッドから呼び出す
/// </summary>
/// <returns>ほかのワールドで使用していない番号</returns>
std::uint64_t AllocateWorldId() {
	static std::uint64_t nextWorldId = 1;

	if (nextWorldId == (std::numeric_limits<std::uint64_t>::max)()) {
		throw std::overflow_error(
		    "RenderWorld: ワールド番号の上限に達しました。");
	}

	return nextWorldId++;
}

/// <summary>
/// 外接箱の全頂点が同じクリップ面の外側にあるか確認する
/// </summary>
/// <param name="corners">モデル座標での外接箱の頂点</param>
/// <param name="localToClip">モデル座標からクリップ座標への行列</param>
/// <returns>true:完全に範囲外 false:描画に残す</returns>
bool IsOutsideClipVolume(const std::array<DirectX::XMFLOAT3, 8> &corners,
                         const DirectX::XMMATRIX &localToClip) {
	using namespace DirectX;
	unsigned outside = 0x3f;
	for (const auto &corner : corners) {
		XMFLOAT4 clip;
		XMStoreFloat4(&clip, XMVector3Transform(XMLoadFloat3(&corner),
		                                        localToClip));
		if (!MathUtils::IsFinite(clip))
			return false;

		// 透視除算前のDirect3Dの範囲。境界の丸め誤差は描画側へ含める。
		const float margin = 1.0e-5f * (std::max)(
		    {1.0f, std::abs(clip.x), std::abs(clip.y), std::abs(clip.z),
		     std::abs(clip.w)});
		const float limit = clip.w + margin;
		const unsigned planes = (clip.x < -limit ? 1u : 0u) |
		                        (clip.x > limit ? 2u : 0u) |
		                        (clip.y < -limit ? 4u : 0u) |
		                        (clip.y > limit ? 8u : 0u) |
		                        (clip.z < -margin ? 16u : 0u) |
		                        (clip.z > limit ? 32u : 0u);
		outside &= planes;
		if (!outside)
			return false;
	}
	return true;
}

} // namespace

/// <summary>
/// 描画物体の格納先と、カメラ・ライトの実体を保持する
/// </summary>
struct RenderWorld::Impl {
	/// <summary>
	/// 共有モデルを使用する物体の情報
	/// </summary>
	struct Object {
		~Object() {
			// モデルへの共有参照を解放する前に終了する
			instance_.Finalize();
		}

		ModelHandle model_;
		DirectX::XMFLOAT4X4 worldMatrix_{1, 0, 0, 0, 0, 1, 0, 0,
		                                0, 0, 1, 0, 0, 0, 0, 1};
		bool visibleInCamera_ = false;
		bool visibleInShadow_ = false;
		ColorTint tint_{};
		ModelInstance instance_;
	};

	/// <summary>
	/// 物体の格納先と、その位置の世代番号
	/// </summary>
	struct Slot {
		std::unique_ptr<Object> object_;
		std::uint64_t generation_ = 1;
	};

	explicit Impl(D3D12Graphics &graphics)
	    : graphics_(graphics), worldId_(AllocateWorldId()) {
	}

	bool Contains(const RenderObjectHandle &handle) const {
		if (handle.worldId_ != worldId_ || handle.index_ >= slots_.size()) {
			return false;
		}

		const Slot &slot = slots_[handle.index_];

		return slot.object_ != nullptr &&
		       slot.generation_ == handle.generation_;
	}

	Object &GetObject(const RenderObjectHandle &handle) {
		if (!Contains(handle)) {
			throw std::out_of_range("RenderWorld: 物体のハンドルが無効です。");
		}

		return *slots_[handle.index_].object_;
	}

	const Object &GetObject(const RenderObjectHandle &handle) const {
		if (!Contains(handle)) {
			throw std::out_of_range("RenderWorld: 物体のハンドルが無効です。");
		}

		return *slots_[handle.index_].object_;
	}

	static void ReleaseSlot(Slot &slot) {
		if (!slot.object_) {
			return;
		}

		slot.object_.reset();

		// 上限に達したスロットは、以降再利用しない
		if (slot.generation_ != (std::numeric_limits<std::uint64_t>::max)()) {
			++slot.generation_;
		}
	}

	bool UpdateVisibleObjects(const DirectX::XMMATRIX &view,
	                          const DirectX::XMMATRIX &projection,
	                          const DirectX::XMMATRIX &lightClip,
	                          std::vector<const MaterialResource *> &materials) {
		using namespace DirectX;
		for (const auto &slot : slots_) {
			if (!slot.object_)
				continue;

			auto &object = *slot.object_;
			const auto &worldMatrix = object.worldMatrix_;
			const auto world = XMLoadFloat4x4(&worldMatrix);
			std::array<XMFLOAT3, 8> corners;
			const bool hasBounds = object.instance_.GetBoundsCorners(corners);
			object.visibleInCamera_ =
			    !hasBounds || !IsOutsideClipVolume(corners, world * view * projection);
			// 画面外の物体も、光源の範囲に入っていれば影を描く。
			object.visibleInShadow_ =
			    shadowSettings_.enabled &&
			    (!hasBounds || !IsOutsideClipVolume(corners, world * lightClip));
			if (!object.visibleInCamera_ && !object.visibleInShadow_)
				continue;

			if (!object.instance_.Update(camera_, worldMatrix, object.tint_))
				return false;
			if (object.visibleInCamera_)
				std::ranges::transform(object.instance_.GetMeshes(), std::back_inserter(materials),
				                       [](const auto &mesh) {
				                       return mesh.GetMaterial()->GetResource().get();
				                       });
		}
		return true;
	}

	// 参照先はRenderWorldより長く保持する
	D3D12Graphics &graphics_;

	const std::uint64_t worldId_;

	std::vector<Slot> slots_;

	std::vector<DebugLine> debugLines_;
	DebugLineBatch debugLineBatches_[D3D12Graphics::kFramesInFlight];
	DebugLineBatch &DebugLines() {
		return debugLineBatches_[graphics_.GetFrameIndex()];
	}
	bool debugLinesUpdated_ = true;

	Camera camera_;
	DirectionalLight light_;
	PointLights pointLights_;
	SpotLights spotLights_;
	std::vector<PointLightData> pointLightData_;
	std::vector<SpotLightData> spotLightData_;
	DirectionalLightsData lightData_{};
	ShadowSettings shadowSettings_;
	ShadowMap shadowMaps_[D3D12Graphics::kFramesInFlight];
	ShadowMap &Shadows() {
		return shadowMaps_[graphics_.GetFrameIndex()];
	}

	bool initialized_ = false;
	bool prepared_ = false;
};

bool RenderWorld::GetCameraMatrices(DirectX::XMFLOAT4X4 &view,
                                    DirectX::XMFLOAT4X4 &projection) const {
	if (!impl_->initialized_ || !impl_->prepared_) {
		return false;
	}

	view = impl_->camera_.GetViewMatrix();
	projection = impl_->camera_.GetProjectionMatrix();

	return true;
}

bool RenderWorld::GetObjectBounds(
    const RenderObjectHandle &handle,
    std::array<DirectX::XMFLOAT3, 8> &corners) const {
	if (!impl_->initialized_ || !impl_->Contains(handle)) {
		return false;
	}

	const Impl &impl = *impl_;
	const auto &object = impl.GetObject(handle);

	const auto &worldMatrix = object.worldMatrix_;

	if (!object.model_.model_) {
		return false;
	}

	std::array<DirectX::XMFLOAT3, 8> transformed{};

	if (!object.instance_.GetBoundsCorners(transformed)) {
		return false;
	}

	using namespace DirectX;

	const XMMATRIX world = XMLoadFloat4x4(&worldMatrix);

	for (auto &corner : transformed) {
		XMStoreFloat3(&corner,
		              XMVector3TransformCoord(XMLoadFloat3(&corner), world));

		if (!MathUtils::IsFinite(corner)) {
			return false;
		}
	}

	corners = transformed;
	return true;
}

bool RenderWorld::AddDebugLine(const DebugLine &line) {
	if (!impl_->initialized_ || !impl_->prepared_ ||
	    !MathUtils::IsFinite(line.start) || !MathUtils::IsFinite(line.end) ||
	    !MathUtils::IsFinite(line.color)) {
		return false;
	}

	impl_->debugLines_.push_back(line);
	impl_->debugLinesUpdated_ = false;

	return true;
}

bool RenderWorld::UpdateDebugLines() {
	if (!impl_->initialized_ || !impl_->prepared_) {
		Logger::Error(
		    "RenderWorld::UpdateDebugLines: 描画データが更新されていません。");
		return false;
	}

	if (impl_->debugLinesUpdated_) {
		return true;
	}

	if (!impl_->DebugLines().Update(impl_->graphics_.GetDevice(),
	                                   impl_->debugLines_)) {
		return false;
	}

	impl_->debugLinesUpdated_ = true;
	return true;
}

RenderWorld::RenderWorld(D3D12Graphics &graphics)
    : impl_(std::make_unique<Impl>(graphics)) {
}

RenderWorld::~RenderWorld() {
	// 呼び出し側でGPUの利用完了を保証してから破棄する
	impl_->DebugLines().Clear();
	impl_->slots_.clear();
	impl_->light_.Finalize();
	impl_->pointLights_.Finalize();
	impl_->spotLights_.Finalize();
}

bool RenderWorld::Initialize() {
	if (impl_->initialized_) {
		Logger::Error("RenderWorld::Initialize: 初期化済みです。");
		return false;
	}

	if (!impl_->graphics_.GetDevice()) {
		Logger::Error("RenderWorld::Initialize: 描画基盤が未初期化です。");
		return false;
	}

	auto &constantBuffers = impl_->graphics_.GetConstantBuffers();
	if (!impl_->light_.Initialize(constantBuffers) ||
	    !impl_->pointLights_.Initialize(constantBuffers) ||
	    !impl_->spotLights_.Initialize(constantBuffers)) {
		return false;
	}

	for (auto &shadows : impl_->shadowMaps_) {
		if (!shadows.Initialize(impl_->graphics_))
			return false;
	}
	impl_->initialized_ = true;
	return true;
}

RenderObjectHandle RenderWorld::CreateObject(const ModelHandle &model) {
	if (!impl_->initialized_) {
		Logger::Error("RenderWorld::CreateObject: 未初期化です。");
		return {};
	}

	if (!model.model_ || model.graphics_ != &impl_->graphics_) {
		Logger::Error("RenderWorld::CreateObject: "
		              "モデルが無効、または描画基盤が異なります。");
		return {};
	}

	try {
		auto object = std::make_unique<Impl::Object>();

		// ModelInstanceが参照するモデルの寿命を保証する
		object->model_ = model;

		if (!object->instance_.Initialize(impl_->graphics_.GetConstantBuffers(),
		                                  *model.model_)) {
			return {};
		}

		// 削除済みで、世代番号が上限に達していない位置を探す
		std::size_t index = 0;

		for (; index < impl_->slots_.size(); ++index) {
			const auto &slot = impl_->slots_[index];

			if (!slot.object_ &&
			    slot.generation_ !=
			        (std::numeric_limits<std::uint64_t>::max)()) {
				break;
			}
		}

		if (index == impl_->slots_.size()) {
			impl_->slots_.emplace_back();
		}

		auto &slot = impl_->slots_[index];
		slot.object_ = std::move(object);

		RenderObjectHandle handle;
		handle.worldId_ = impl_->worldId_;
		handle.index_ = index;
		handle.generation_ = slot.generation_;

		impl_->prepared_ = false;
		return handle;
	} catch (const std::exception &error) {
		Logger::Error(std::format(
		    "RenderWorldの物体作成中に例外が発生しました: {}", error.what()));

		return {};
	}
}

bool RenderWorld::Contains(const RenderObjectHandle &handle) const {
	return impl_->Contains(handle);
}

bool RenderWorld::DestroyObject(const RenderObjectHandle &handle) {
	if (!Contains(handle)) {
		return false;
	}

	impl_->ReleaseSlot(impl_->slots_[handle.index_]);

	impl_->prepared_ = false;
	return true;
}

bool RenderWorld::SetWorldMatrix(const RenderObjectHandle &handle,
                                 const DirectX::XMFLOAT4X4 &matrix) {
	DirectX::XMFLOAT4X4 inverse;

	if (!impl_->Contains(handle) ||
	    !TransformUtils::TryInverseWorldMatrix(matrix, inverse)) {
		return false;
	}

	auto &object = impl_->GetObject(handle);
	object.worldMatrix_ = matrix;
	impl_->prepared_ = false;
	return true;
}

bool RenderWorld::SetColorTint(const RenderObjectHandle &handle,
                               const ColorTint &tint) {
	if (!impl_->Contains(handle) || !tint.IsValid()) {
		return false;
	}

	impl_->GetObject(handle).tint_ = tint;
	impl_->prepared_ = false;
	return true;
}

void RenderWorld::SetDirectionalLights(const DirectionalLightsData &lights) {
	impl_->lightData_ = lights;
	impl_->prepared_ = false;
}

bool RenderWorld::SetCameraPose(const CameraPose &pose) {
	if (!impl_->camera_.SetPose(pose)) {
		return false;
	}

	impl_->prepared_ = false;
	return true;
}

bool RenderWorld::Update(int width, int height) {
	impl_->prepared_ = false;

	impl_->debugLines_.clear();
	impl_->DebugLines().Clear();
	impl_->debugLinesUpdated_ = true;

	if (!impl_->initialized_) {
		Logger::Error("RenderWorld::Update: 未初期化です。");
		return false;
	}

	if (!impl_->camera_.Update(width, height)) {
		Logger::Error("RenderWorld::Update: 描画領域のサイズが無効です。");
		return false;
	}

	if (!impl_->light_.Update(impl_->lightData_) ||
	    !impl_->pointLights_.Update(impl_->pointLightData_) ||
	    !impl_->spotLights_.Update(impl_->spotLightData_)) {
		return false;
	}

	using namespace DirectX;
	const auto view = XMLoadFloat4x4(&impl_->camera_.GetViewMatrix());
	const auto projection =
	    XMLoadFloat4x4(&impl_->camera_.GetProjectionMatrix());
	XMFLOAT4X4 lightViewProjection;
	if (impl_->shadowSettings_.enabled) {
		const auto shadowIndex = impl_->lightData_.shadowIndex;
		const auto &shadowLight =
		    impl_->lightData_.lights[shadowIndex < 0 ? 0 : shadowIndex];
		if (!ShadowCamera::Build(impl_->camera_.GetViewMatrix(),
		                         shadowLight.direction, impl_->shadowSettings_,
		                         lightViewProjection))
			return false;
	} else {
		XMStoreFloat4x4(&lightViewProjection, XMMatrixIdentity());
	}
	const auto lightClip = XMLoadFloat4x4(&lightViewProjection);
	std::vector<const MaterialResource *> materials;

	if (!impl_->UpdateVisibleObjects(view, projection, lightClip, materials))
		return false;

	if (!impl_->Shadows().Update(lightViewProjection, impl_->shadowSettings_,
	                            materials))
		return false;
	impl_->prepared_ = true;
	return true;
}

void RenderWorld::Draw(MeshRenderer &renderer,
                       const DebugLineRenderer &debugRenderer) const {
	if (!impl_->prepared_ || !impl_->debugLinesUpdated_) {
		Logger::Error(
		    "RenderWorld::Draw: 物体または線の更新が完了していません。");
		return;
	}

	// 次の描画では、再びUpdateを必要とする
	impl_->prepared_ = false;

	auto *commandList = impl_->graphics_.GetCommandList();

	if (!commandList) {
		Logger::Error("RenderWorld::Draw: コマンドリストがありません。");
		return;
	}

	ID3D12PipelineState *currentPipeline = nullptr;
	for (const auto &slot : impl_->slots_) {
		if (!slot.object_ || !slot.object_->visibleInCamera_) {
			continue;
		}

		impl_->graphics_.RetainForFrame(slot.object_->model_.model_);
		for (const auto &mesh : slot.object_->instance_.GetMeshes()) {
			if (const auto *material = mesh.GetMaterial())
				impl_->graphics_.RetainForFrame(material->GetResource());
		}
		slot.object_->instance_.Draw(commandList, renderer, impl_->light_,
		                             impl_->pointLights_, impl_->spotLights_,
		                             impl_->Shadows(), currentPipeline);
	}

	// モデルの深度を使い、登録された線をまとめて描画する
	if (impl_->DebugLines().GetVertexCount() != 0) {
		impl_->graphics_.RetainForFrame(impl_->DebugLines().GetResource());
		debugRenderer.Draw(commandList, impl_->DebugLines(),
		                   impl_->camera_.GetViewMatrix(),
		                   impl_->camera_.GetProjectionMatrix());
	}
}

bool RenderWorld::Uses(const D3D12Graphics &graphics) const {
	return &impl_->graphics_ == &graphics;
}

bool RenderWorld::CreatePickingRay(float imageX, float imageY, Ray &ray) const {
	return impl_->initialized_ && impl_->prepared_ &&
	       impl_->camera_.CreatePickingRay(imageX, imageY, ray);
}

RenderObjectHandle
RenderWorld::Pick(float imageX, float imageY, float &distance,
                  std::span<const RenderObjectHandle> excluded) const {
	Ray worldRay;

	if (!CreatePickingRay(imageX, imageY, worldRay)) {
		return {};
	}

	using namespace DirectX;

	const XMVECTOR worldOrigin = XMLoadFloat3(&worldRay.origin);
	const XMVECTOR worldDirection = XMLoadFloat3(&worldRay.direction);

	float nearestDistance = worldRay.maxDistance;
	RenderObjectHandle nearestHandle;

	for (std::size_t index = 0; index < impl_->slots_.size(); ++index) {
		const auto &slot = impl_->slots_[index];

		if (!slot.object_) {
			continue;
		}

		RenderObjectHandle candidate;
		candidate.worldId_ = impl_->worldId_;
		candidate.index_ = index;
		candidate.generation_ = slot.generation_;

		if (std::find(excluded.begin(), excluded.end(), candidate) !=
		    excluded.end()) {
			continue;
		}

		const auto &object = *slot.object_;

		const auto &worldMatrix = object.worldMatrix_;
		XMFLOAT4X4 inverse;

		if (!object.model_.model_ ||
		    !TransformUtils::TryInverseWorldMatrix(worldMatrix, inverse)) {
			continue;
		}

		const XMMATRIX inverseWorld = XMLoadFloat4x4(&inverse);

		// レイをモデルのローカル座標へ変換する
		const XMVECTOR localOrigin =
		    XMVector3TransformCoord(worldOrigin, inverseWorld);

		const XMVECTOR localDirection =
		    XMVector3TransformNormal(worldDirection, inverseWorld);

		const float directionLength =
		    XMVectorGetX(XMVector3Length(localDirection));

		if (!std::isfinite(directionLength) || directionLength <= 0.0f) {
			continue;
		}

		Ray localRay;
		XMStoreFloat3(&localRay.origin, localOrigin);
		XMStoreFloat3(&localRay.direction,
		              XMVectorScale(localDirection, 1.0f / directionLength));

		float localDistance = 0.0f;

		if (!object.instance_.Raycast(localRay, localDistance)) {
			continue;
		}

		// ローカル座標の距離を、ワールド座標の距離へ戻す
		const float worldDistance = localDistance / directionLength;

		if (!std::isfinite(worldDistance) || worldDistance < 0.0f ||
		    worldDistance >= nearestDistance) {
			continue;
		}

		nearestDistance = worldDistance;

		nearestHandle = candidate;
	}

	if (Contains(nearestHandle)) {
		distance = nearestDistance;
	}

	return nearestHandle;
}

bool RenderWorld::SetCameraSettings(const CameraSettings &settings) {
	if (!impl_->camera_.SetSettings(settings)) {
		return false;
	}

	impl_->prepared_ = false;
	return true;
}

MaterialData *RenderWorld::SetMaterial(const RenderObjectHandle &handle, std::size_t slot,
                                       const MaterialHandle &material) {
	if (!impl_->Contains(handle) ||
	    (material && material.device_ != impl_->graphics_.GetDevice())) {
		return nullptr;
	}

	auto *data = impl_->GetObject(handle).instance_.SetMaterial(slot, material.resource_);
	if (data)
		impl_->prepared_ = false;
	return data;
}

bool RenderWorld::SetPointLights(std::span<const PointLightData> lights) {
	if (!impl_->initialized_ ||
	    lights.size() > PointLightData::kMaximumLights ||
	    !std::all_of(lights.begin(), lights.end(),
	                 [](const auto &light) { return light.IsValid(); })) {
		return false;
	}

	std::vector<PointLightData> next(lights.begin(), lights.end());
	impl_->pointLightData_.swap(next);
	impl_->prepared_ = false;
	return true;
}

bool RenderWorld::SetSpotLights(std::span<const SpotLightData> lights) {
	if (!impl_->initialized_ || lights.size() > SpotLightData::kMaximumLights ||
	    !std::all_of(lights.begin(), lights.end(),
	                 [](const auto &light) { return light.IsValid(); })) {
		return false;
	}

	std::vector<SpotLightData> next(lights.begin(), lights.end());
	impl_->spotLightData_.swap(next);
	impl_->prepared_ = false;
	return true;
}

bool RenderWorld::SetShadows(const ShadowSettings &settings) {
	if (!settings.IsValid())
		return false;
	impl_->shadowSettings_ = settings;
	return true;
}

void RenderWorld::DrawShadows(MeshRenderer &renderer) const {
	if (!impl_->prepared_)
		return;
	auto *commands = impl_->graphics_.GetCommandList();
	impl_->Shadows().RetainForFrame(impl_->graphics_);
	if (!impl_->Shadows().Begin(commands))
		return;
	ID3D12PipelineState *currentPipeline = nullptr;
	for (const auto &slot : impl_->slots_) {
		if (slot.object_ && slot.object_->visibleInShadow_) {
			impl_->graphics_.RetainForFrame(slot.object_->model_.model_);
			for (const auto &mesh : slot.object_->instance_.GetMeshes())
				renderer.DrawShadow(commands, mesh, impl_->Shadows(),
				                    currentPipeline);
		}
	}

	impl_->Shadows().End(*commands);
}

bool RenderWorld::SetAnimationPose(const RenderObjectHandle &handle,
                                   const ModelAnimationPose *pose) {
	if (!impl_->initialized_ || !impl_->Contains(handle))
		return false;
	if (!impl_->GetObject(handle).instance_.SetAnimationPose(pose))
		return false;
	impl_->prepared_ = false;
	return true;
}
