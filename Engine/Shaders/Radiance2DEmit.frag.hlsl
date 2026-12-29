// Radiance buffer of the content-driven 2D light (#345): what a sprite emits in rgb, whether it is solid in a.
// Only emissive and Occluder sprites are drawn, without blending, so the sprite on top wins the texel.
// Paired with Sprite.vert.hlsl. MUST match the CPU meaning in Snowstorm/Render/Light2DRadiance.hpp.

SamplerState PointSampler : register(s1, space1);
SamplerState LinearSampler : register(s2, space1);

Texture2D Textures[] : register(t0, space3);

static const uint kSpriteFlagLinear = 1u;
static const uint kSpriteFlagEmissive = 4u;
static const uint kSpriteFlagOccluder = 8u;

struct SpriteVSOut
{
	float4 PositionCS : SV_Position;
	float2 UV : TEXCOORD0;
	nointerpolation float4 Tint : TEXCOORD1;
	nointerpolation uint TextureIndex : TEXCOORD2;
	nointerpolation uint Flags : TEXCOORD3;
	nointerpolation uint EmissiveIndex : TEXCOORD4;
	nointerpolation float EmissiveIntensity : TEXCOORD5;
};

float4 SampleSprite(uint index, uint flags, float2 uv)
{
	const Texture2D tex = Textures[NonUniformResourceIndex(index)];
	return (flags & kSpriteFlagLinear) != 0 ? tex.Sample(LinearSampler, uv) : tex.Sample(PointSampler, uv);
}

float4 main(SpriteVSOut i) : SV_Target0
{
	const float alpha = SampleSprite(i.TextureIndex, i.Flags, i.UV).a * i.Tint.a;
	float3 emitted = 0.0;
	if ((i.Flags & kSpriteFlagEmissive) != 0)
	{
		const float4 glow = SampleSprite(i.EmissiveIndex, i.Flags, i.UV);
		emitted = glow.rgb * glow.a * i.EmissiveIntensity * alpha;
	}
	const bool solid = (i.Flags & kSpriteFlagOccluder) != 0 && alpha >= 0.5;
	if (!solid && !any(emitted > 0.0))
	{
		discard;
	}
	return float4(emitted, solid ? 1.0 : 0.0);
}
