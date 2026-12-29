// One triangle over the whole target, for the content-driven 2D light passes (#345). Standalone like
// Sprite.vert.hlsl: the fragment stages read SV_Position and bindless textures, so there is nothing to pass on.

float4 main(uint vertexId : SV_VertexID) : SV_Position
{
	const float2 uv = float2((vertexId << 1) & 2, vertexId & 2);
	return float4(uv * 2.0 - 1.0, 0.0, 1.0);
}
