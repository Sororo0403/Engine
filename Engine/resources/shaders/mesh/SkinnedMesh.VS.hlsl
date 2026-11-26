#include "Skinning.hlsli"
#include "Mesh.hlsli"

VertexOutput VSMain(SkinnedVertexInput input) {
	float3 position, normal;
	SkinVertex(input, position, normal);
	return TransformMeshVertex(position, normal, input.color, input.texcoord);
}
