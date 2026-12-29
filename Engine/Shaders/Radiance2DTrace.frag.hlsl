// Content-driven 2D light (#345): a fan of rays per light-buffer pixel, marched through the jump-flood field,
// added onto the light buffer. MUST match MarchRadiance and GatherRadiance in
// Snowstorm/Render/Light2DRadiance.hpp. Paired with Radiance2D.vert.hlsl.

Texture2D Textures[] : register(t0, space3);

// MUST match the constants of the same names in Light2DRadiance.hpp.
static const uint kRadianceMaxSteps = 64;
static const uint kRadianceSurfaceDepth = 8;

// MUST match TracePush in Light2DGIPass.cpp.
struct TracePush
{
	uint Radiance; // bindless
	uint Field;    // bindless
	uint Rays;
	float Intensity;
	uint2 Size;
};
[[vk::push_constant]] TracePush gTrace;

bool Emits(float4 t)
{
	return any(t.rgb > 0.0);
}

bool Occupied(float4 t)
{
	return t.a > 0.5 || Emits(t);
}

bool Outside(int2 texel)
{
	return any(texel < 0) || any(texel >= int2(gTrace.Size));
}

float4 Radiance(int2 texel)
{
	return Textures[gTrace.Radiance].Load(int3(texel, 0));
}

// Where to start marching: a ray that starts inside a plain solid first walks out of it.
float SurfaceExit(float2 origin, float2 direction)
{
	const float4 start = Radiance(int2(origin));
	if (!Occupied(start) || Emits(start))
	{
		return 0.0;
	}
	for (uint i = 1; i < kRadianceSurfaceDepth; ++i)
	{
		const int2 texel = int2(floor(origin + direction * float(i)));
		if (Outside(texel) || !Occupied(Radiance(texel)) || Emits(Radiance(texel)))
		{
			return float(i);
		}
	}
	return float(kRadianceSurfaceDepth);
}

float3 March(float2 origin, float2 direction)
{
	float t = SurfaceExit(origin, direction);
	for (uint i = 0; i < kRadianceMaxSteps; ++i)
	{
		const int2 texel = int2(floor(origin + direction * t));
		if (Outside(texel))
		{
			break;
		}
		const float4 value = Radiance(texel);
		if (Occupied(value))
		{
			return value.rgb;
		}
		const float4 seed = Textures[gTrace.Field].Load(int3(texel, 0));
		if (seed.z == 0.0)
		{
			break;
		}
		t += max(distance(seed.xy, float2(texel) + 0.5) - 1.414, 0.5);
	}
	return 0.0;
}

float4 main(float4 position : SV_Position) : SV_Target0
{
	const float4 own = Radiance(int2(position.xy));
	if (Emits(own))
	{
		return float4(own.rgb * gTrace.Intensity, 1.0);
	}

	const float jitter = frac(52.9829189 * frac(dot(position.xy, float2(0.06711056, 0.00583715))));
	float3 sum = 0.0;
	for (uint k = 0; k < gTrace.Rays; ++k)
	{
		const float angle = (float(k) + jitter) / float(gTrace.Rays) * 6.28318530718;
		sum += March(position.xy, float2(cos(angle), sin(angle)));
	}
	return float4(sum * (gTrace.Intensity / float(max(gTrace.Rays, 1u))), 1.0);
}
