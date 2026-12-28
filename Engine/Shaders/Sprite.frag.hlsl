// Sprite pass, fragment stage: the texel times the tint, blended straight-alpha over what is behind. A lit
// sprite is also multiplied by the 2D light buffer at its screen position.
// Paired with Sprite.vert.hlsl.

SamplerState PointSampler : register(s1, space1);
SamplerState LinearSampler : register(s2, space1);

Texture2D Textures[] : register(t0, space3);

static const uint kSpriteFlagLinear = 1u;
static const uint kSpriteFlagLit = 2u;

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
};

float4 main(SpriteVSOut i) : SV_Target0
{
	// One draw covers sprites with different textures, so the index is not dynamically uniform.
	const Texture2D tex = Textures[NonUniformResourceIndex(i.TextureIndex)];
	const float4 texel = (i.Flags & kSpriteFlagLinear) != 0 ? tex.Sample(LinearSampler, i.UV)
	                                                         : tex.Sample(PointSampler, i.UV);
	float4 color = texel * i.Tint;
	if ((i.Flags & kSpriteFlagLit) != 0)
	{
		const Texture2D lights = Textures[gSprite.LightTexture];
		color.rgb *= lights.SampleLevel(LinearSampler, i.PositionCS.xy * gSprite.InvTargetSize, 0).rgb;
	}
	return color;
}
