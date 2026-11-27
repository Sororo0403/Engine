#include "graphics/mesh/MeshInstance.h"
#include "core/Logger.h"
#include "graphics/material/Material.h"

bool MeshInstance::Initialize(ConstantBufferPool &pool, const Mesh &mesh,
                              const Material &material,
                              const D3D12_VERTEX_BUFFER_VIEW *weights) {
	if (constantBuffer_.IsInitialized() || mesh_ || material_ ||
	    material.GetConstantBufferAddress() == 0 ||
	    material.GetTextureSrv().ptr == 0) {
		Logger::Error(
		    "MeshInstance::Initialize: 引数が無効、または初期化済みです。");
		return false;
	}

	TransformationConstants initialValue{};
	DirectX::XMStoreFloat4x4(&initialValue.world, DirectX::XMMatrixIdentity());
	DirectX::XMStoreFloat4x4(&initialValue.worldViewProjection,
	                         DirectX::XMMatrixIdentity());
	DirectX::XMStoreFloat4x4(&initialValue.worldInverseTranspose,
	                         DirectX::XMMatrixIdentity());

	if (!constantBuffer_.Initialize(pool, initialValue)) {
		return false;
	}

	if (weights) {
		if (!weights->BufferLocation || !weights->SizeInBytes ||
		    weights->StrideInBytes != sizeof(ModelVertexWeights)) {
			constantBuffer_.Finalize();
			return false;
		}

		auto buffer = std::make_unique<ConstantBuffer<SkinningConstants>>();

		if (!buffer->Initialize(pool)) {
			constantBuffer_.Finalize();
			return false;
		}

		skinning_ = std::move(buffer);
		weights_ = weights;
	}

	mesh_ = &mesh;
	material_ = &material;

	return true;
}

bool MeshInstance::UpdateTransform(const TransformationConstants &constants) {
	if (!constantBuffer_.IsInitialized()) {
		Logger::Error("MeshInstance::UpdateTransform: 未初期化です。");
		return false;
	}

	constantBuffer_.Update(constants);
	return true;
}

const Mesh *MeshInstance::GetMesh() const {
	return mesh_;
}

const Material *MeshInstance::GetMaterial() const {
	return material_;
}

D3D12_GPU_VIRTUAL_ADDRESS
MeshInstance::GetConstantBufferAddress() const {
	return constantBuffer_.GetGPUVirtualAddress();
}

void MeshInstance::Finalize() {
	constantBuffer_.Finalize();
	skinning_.reset();
	weights_ = nullptr;
	mesh_ = nullptr;
	material_ = nullptr;
}

bool MeshInstance::UpdateSkinning(const SkinningConstants &constants) {
	return skinning_ &&
	       constants.boneCount <= ModelAnimationData::kMaximumBones &&
	       skinning_->Update(constants);
}

D3D12_GPU_VIRTUAL_ADDRESS MeshInstance::GetSkinningAddress() const {
	return skinning_ ? skinning_->GetGPUVirtualAddress() : 0;
}

const D3D12_VERTEX_BUFFER_VIEW *MeshInstance::GetSkinningWeights() const {
	return weights_;
}
