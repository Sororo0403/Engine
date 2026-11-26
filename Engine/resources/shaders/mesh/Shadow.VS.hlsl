#include "Mesh.hlsli"

float4 VSMain(float3 position : POSITION0) : SV_Position {
	return mul(mul(float4(position, 1.0f), world), shadowViewProjection);
}
