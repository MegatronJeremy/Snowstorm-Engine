// 2D light buffer pass, vertex stage (#345): one quad per point light over the square its radius reaches.
// Standalone like Sprite.vert.hlsl: set 1 only, no vertex buffer. Paired with Light2D.frag.hlsl.

// MUST match Light2DInstance in Snowstorm/Render/Light2DMath.hpp.
struct Light2DInstance
{
	float4 PositionRadius; // xyz world position, w radius
	float4 ColorFalloff;   // rgb colour times intensity, w falloff exponent
};

StructuredBuffer<Light2DInstance> Lights : register(t0, space1);

// BaseInstance: several viewports share one per-frame instance buffer, and SV_InstanceID starts at 0.
struct Light2DPush
{
	float4x4 ViewProjection;
	uint BaseInstance;
};
[[vk::push_constant]] Light2DPush gLight;

struct Light2DVSOut
{
	float4 PositionCS : SV_Position;
	float2 Offset : TEXCOORD0; // from the centre, in radii
	nointerpolation float4 ColorFalloff : TEXCOORD1;
};

static const float2 kCorners[6] = {
	float2(-1.0, -1.0), float2(1.0, -1.0), float2(1.0, 1.0),
	float2(-1.0, -1.0), float2(1.0, 1.0), float2(-1.0, 1.0)};

Light2DVSOut main(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
	const Light2DInstance light = Lights[gLight.BaseInstance + instanceId];
	const float2 corner = kCorners[vertexId];
	const float3 world = light.PositionRadius.xyz + float3(corner * light.PositionRadius.w, 0.0);

	Light2DVSOut o;
	o.PositionCS = mul(float4(world, 1.0), gLight.ViewProjection);
	o.Offset = corner;
	o.ColorFalloff = light.ColorFalloff;
	return o;
}
