// Sprite pass, fragment stage: the texel times the tint, blended straight-alpha over what is behind. A lit
// sprite is also multiplied by the 2D light buffer at its screen position. An emissive map is added after
// that multiply, so it glows at its authored colour in the dark.
// Paired with Sprite.vert.hlsl.

SamplerState PointSampler : register(s1, space1);
SamplerState LinearSampler : register(s2, space1);

Texture2D Textures[] : register(t0, space3);

static const uint kSpriteFlagLinear = 1u;
static const uint kSpriteFlagLit = 2u;
static const uint kSpriteFlagEmissive = 4u;

// MUST match SpritePush in Sprite.vert.hlsl and SpritePass.cpp.
struct SpritePush
{
	float4x4 ViewProjection;
	uint BaseInstance;
	uint LightTexture;    // bindless index, valid when a lit sprite is in the draw
	float2 InvTargetSize; // 1 / size of the target the sprites draw into
};
[[vk::push_constant]] SpritePush gSprite;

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
	// One draw covers sprites with different textures, so the index is not dynamically uniform.
	const Texture2D tex = Textures[NonUniformResourceIndex(index)];
	return (flags & kSpriteFlagLinear) != 0 ? tex.Sample(LinearSampler, uv) : tex.Sample(PointSampler, uv);
}

float4 main(SpriteVSOut i) : SV_Target0
{
	float4 color = SampleSprite(i.TextureIndex, i.Flags, i.UV) * i.Tint;
	if ((i.Flags & kSpriteFlagLit) != 0)
	{
		const Texture2D lights = Textures[gSprite.LightTexture];
		color.rgb *= lights.SampleLevel(LinearSampler, i.PositionCS.xy * gSprite.InvTargetSize, 0).rgb;
	}
	if ((i.Flags & kSpriteFlagEmissive) != 0)
	{
		const float4 glow = SampleSprite(i.EmissiveIndex, i.Flags, i.UV);
		color.rgb += glow.rgb * glow.a * i.EmissiveIntensity;
	}
	return color;
}
