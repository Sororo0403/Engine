#include "Skinning.hlsli"

#include "Mesh.hlsli"

float4 VSMain(SkinnedVertexInput input) : SV_Position {
	float3 position, normal;
	SkinVertex(input, position, normal);
	return mul(mul(float4(position, 1), world), shadowViewProjection);
}
