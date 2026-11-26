#include "Mesh.hlsli"

cbuffer ShadowBuffer : register(b5) {
	row_major float4x4 shadowViewProjection;
};

float4 VSMain(float3 position : POSITION0) : SV_Position {
	return mul(mul(float4(position, 1.0f), world), shadowViewProjection);
}
