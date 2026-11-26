#include "Mesh.hlsli"

struct VertexInput {
	float3 position : POSITION0;
	float4 color : COLOR0;
	float2 texcoord : TEXCOORD0;
	float3 normal : NORMAL0;
};

VertexOutput VSMain(VertexInput input) {
	return TransformMeshVertex(input.position, input.normal, input.color, input.texcoord);
}
