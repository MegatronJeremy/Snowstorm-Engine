// Jump flood over the radiance buffer (#345): per texel, the centre of the nearest occupied texel. Step 0 seeds
// from the radiance buffer, each later pass looks at the 3x3 neighbours Step texels apart.
// MUST match JumpFlood in Snowstorm/Render/Light2DRadiance.hpp. Paired with Radiance2D.vert.hlsl.

Texture2D Textures[] : register(t0, space3);

// MUST match FloodPush in Light2DGIPass.cpp.
struct FloodPush
{
	uint Source; // bindless: the radiance buffer when Step is 0, otherwise the previous field
	uint Step;
	uint2 Size;
};
[[vk::push_constant]] FloodPush gFlood;

// xy seed centre, z 1 when there is a seed.
float4 main(float4 position : SV_Position) : SV_Target0
{
	const Texture2D source = Textures[gFlood.Source];
	const int2 pixel = int2(position.xy);
	if (gFlood.Step == 0)
	{
		const float4 t = source.Load(int3(pixel, 0));
		const bool occupied = t.a > 0.5 || any(t.rgb > 0.0);
		return occupied ? float4(position.xy, 1.0, 0.0) : float4(0.0, 0.0, 0.0, 0.0);
	}

	float4 best = 0.0;
	float bestDistance = 0.0;
	for (int n = 0; n < 9; ++n)
	{
		const int2 q = pixel + int2(n % 3 - 1, n / 3 - 1) * int(gFlood.Step);
		if (any(q < 0) || any(q >= int2(gFlood.Size)))
		{
			continue;
		}
		const float4 seed = source.Load(int3(q, 0));
		const float d = distance(seed.xy, position.xy);
		if (seed.z > 0.0 && (best.z == 0.0 || d < bestDistance))
		{
			best = seed;
			bestDistance = d;
		}
	}
	return best;
}
