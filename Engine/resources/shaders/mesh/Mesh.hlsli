cbuffer Transformation : register(b0) {
	row_major float4x4 worldViewProjection;
	row_major float4x4 worldInverseTranspose;
	row_major float4x4 world;
};

cbuffer ShadowBuffer : register(b5) {
	row_major float4x4 shadowViewProjection;
	float shadowStrength;
	float shadowBias;
	float shadowNormalBias;
	uint shadowEnabled;
	float shadowTexelSize;
	float3 shadowPadding;
};

struct VertexOutput {
	float4 position : SV_Position;
	float4 color : COLOR0;
	float2 texcoord : TEXCOORD0;
	float3 normal : NORMAL0;
	float3 worldPosition : TEXCOORD1;
};

VertexOutput TransformMeshVertex(float3 position, float3 normal, float4 color,
                                 float2 texcoord) {
	VertexOutput output;
	float4 localPosition = float4(position, 1.0f);
	output.position = mul(localPosition, worldViewProjection);
	output.worldPosition = mul(localPosition, world).xyz;
	output.normal = mul(normal, (float3x3)worldInverseTranspose);
	output.color = color;
	output.texcoord = texcoord;
	return output;
}
