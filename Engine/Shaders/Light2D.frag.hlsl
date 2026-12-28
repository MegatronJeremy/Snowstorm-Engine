// 2D light buffer pass, fragment stage (#345): a radial falloff, added onto the ambient clear.
// MUST match Light2DAttenuation in Snowstorm/Render/Light2DMath.hpp. Paired with Light2D.vert.hlsl.

struct Light2DVSOut
{
	float4 PositionCS : SV_Position;
	float2 Offset : TEXCOORD0;
	nointerpolation float4 ColorFalloff : TEXCOORD1;
};

float4 main(Light2DVSOut i) : SV_Target0
{
	const float distanceSq = dot(i.Offset, i.Offset);
	if (distanceSq >= 1.0)
	{
		discard;
	}
	const float attenuation = pow(1.0 - distanceSq, max(i.ColorFalloff.w, 0.01));
	return float4(i.ColorFalloff.rgb * attenuation, 1.0);
}
