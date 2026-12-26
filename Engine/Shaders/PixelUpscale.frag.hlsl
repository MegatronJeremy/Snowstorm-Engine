// Integer nearest upscale of a pixel-perfect camera's image (PixelUpscalePass). Load on whole pixel
// coordinates rather than a sampler, so every source texel covers exactly Scale x Scale pixels. Pixels
// outside the image are the letterbox. Paired with Fullscreen.vert.hlsl.

struct PixelUpscalePush
{
	int2 Offset; // top-left of the upscaled image, negative when cropped
	int2 Size;   // source image
	int Scale;
};
[[vk::push_constant]] PixelUpscalePush gPush;

Texture2D SourceTex : register(t4, space1);

struct FullscreenVSOut
{
	float4 PositionCS : SV_Position;
	float2 NDC : TEXCOORD0;
};

float4 main(FullscreenVSOut input) : SV_Target
{
	const int2 p = int2(input.PositionCS.xy) - gPush.Offset;
	// Tested before dividing: integer division rounds a negative p toward zero, into the image.
	if (any(p < 0) || any(p >= gPush.Size * gPush.Scale))
	{
		return float4(0.0, 0.0, 0.0, 1.0);
	}
	return float4(SourceTex.Load(int3(p / gPush.Scale, 0)).rgb, 1.0);
}
