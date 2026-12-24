// Neural upscaler pair fusion (#101): two consecutive conv layers in one dispatch, second(first(InMap)), with
// the intermediate feature map held in groupshared memory and never written to global memory (one dispatch, one
// barrier, one descriptor set and one feature map fewer than two NeuralConv dispatches). Conv2DPairReference in
// NeuralMath.hpp is the CPU reference: outside the image the intermediate is ZERO (the second layer's padding),
// not first(zero-padded input).
//
// Each 8x8 group computes the 10x10 intermediate tile its outputs read, from a 12x12 input tile cached one
// channel at a time, so the first layer's MACs are recomputed 100/64 = 1.56x. Same weight layout as
// NeuralConv.comp.hlsl. Both precisions use this path, because a per-pixel recompute would cost 9x.

#ifdef SS_FP16
StructuredBuffer<float16_t> Weights : register(t1, space0);
#else
StructuredBuffer<float> Weights : register(t1, space0);
#endif
StructuredBuffer<float> InMap : register(t0, space0);    // CHW, InChannels*H*W floats
RWStructuredBuffer<float> OutMap : register(u2, space0); // CHW, OutChannels*H*W floats

cbuffer PairCB : register(b3, space0)
{
	uint2 Size;
	uint InChannels;
	uint MidChannels; // <= MAX_PAIR_CHANNELS
	uint OutChannels; // <= MAX_PAIR_CHANNELS
	uint FirstKernel; // 1 or 3
	uint FirstActivation;
	uint FirstWeightOffset;
	uint FirstBiasOffset;
	uint SecondKernel; // 1 or 3
	uint SecondActivation;
	uint SecondWeightOffset;
	uint SecondBiasOffset;
};

#define TILE 8
#define MID_DIM (TILE + 2)  // 10: output tile plus the second layer's radius
#define IN_DIM (MID_DIM + 2) // 12: intermediate tile plus the first layer's radius
#define MID_TEXELS (MID_DIM * MID_DIM)
#define IN_TEXELS (IN_DIM * IN_DIM)
#define THREADS (TILE * TILE)
#define MAX_PAIR_CHANNELS 16      // MUST match Neural::kMaxFusedPairChannels
// The kernel loops have fixed trip counts so every unroll succeeds and no accumulator is indexed at run time.
#define MAX_KERNEL 3

groupshared float gIn[IN_TEXELS];                      // one input channel's halo tile
groupshared float gMid[MAX_PAIR_CHANNELS * MID_TEXELS]; // every intermediate channel's halo tile

float ReadInClamped(int x, int y, uint c)
{
	if (x < 0 || y < 0 || x >= (int)Size.x || y >= (int)Size.y)
	{
		return 0.0f;
	}
	return InMap[(c * Size.y + (uint)y) * Size.x + (uint)x];
}

// First-layer MACs of input channel ic (cached in gIn) for intermediate tile texel t.
void AccumulateTexel(uint t, uint ic, inout float acc[MAX_PAIR_CHANNELS])
{
	const uint winX = t % MID_DIM + 1 - FirstKernel / 2;
	const uint winY = t / MID_DIM + 1 - FirstKernel / 2;
	[unroll] for (uint m = 0; m < MAX_PAIR_CHANNELS; ++m)
	{
		if (m < MidChannels)
		{
			const uint wBase = FirstWeightOffset + (m * InChannels + ic) * FirstKernel * FirstKernel;
			float sum = 0.0f;
			[unroll] for (uint ky = 0; ky < MAX_KERNEL; ++ky)
			{
				[unroll] for (uint kx = 0; kx < MAX_KERNEL; ++kx)
				{
					if (ky < FirstKernel && kx < FirstKernel)
					{
						sum += gIn[(winY + ky) * IN_DIM + (winX + kx)] * (float)Weights[wBase + ky * FirstKernel + kx];
					}
				}
			}
			acc[m] += sum;
		}
	}
}

void StoreTexel(uint t, int2 midOrigin, float acc[MAX_PAIR_CHANNELS])
{
	const int2 p = midOrigin + int2(t % MID_DIM, t / MID_DIM);
	const bool inside = p.x >= 0 && p.y >= 0 && p.x < (int)Size.x && p.y < (int)Size.y;
	[unroll] for (uint m = 0; m < MAX_PAIR_CHANNELS; ++m)
	{
		if (m < MidChannels)
		{
			float v = acc[m];
			if (FirstActivation == 1 && v < 0.0f)
			{
				v = 0.0f;
			}
			gMid[m * MID_TEXELS + t] = inside ? v : 0.0f;
		}
	}
}

[numthreads(TILE, TILE, 1)]
void main(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint3 id : SV_DispatchThreadID)
{
	const int2 midOrigin = int2(gid.xy) * TILE - 1;
	const int2 inOrigin = midOrigin - 1;
	const uint threadIdx = gtid.y * TILE + gtid.x;
	const uint secondR = SecondKernel / 2;

	// Two plain arrays, one per owned texel, indexed only by unrolled constants: a [2][N] array indexed by the
	// texel loop went to scratch.
	float midAcc0[MAX_PAIR_CHANNELS];
	float midAcc1[MAX_PAIR_CHANNELS];
	[unroll] for (uint m = 0; m < MAX_PAIR_CHANNELS; ++m)
	{
		const float bias = m < MidChannels ? (float)Weights[FirstBiasOffset + m] : 0.0f;
		midAcc0[m] = bias;
		midAcc1[m] = bias;
	}

	for (uint ic = 0; ic < InChannels; ++ic)
	{
		for (uint t = threadIdx; t < IN_TEXELS; t += THREADS)
		{
			gIn[t] = ReadInClamped(inOrigin.x + (int)(t % IN_DIM), inOrigin.y + (int)(t / IN_DIM), ic);
		}
		GroupMemoryBarrierWithGroupSync();

		AccumulateTexel(threadIdx, ic, midAcc0);
		if (threadIdx + THREADS < MID_TEXELS)
		{
			AccumulateTexel(threadIdx + THREADS, ic, midAcc1);
		}
		GroupMemoryBarrierWithGroupSync(); // every read of gIn done before the next channel overwrites it
	}

	StoreTexel(threadIdx, midOrigin, midAcc0);
	if (threadIdx + THREADS < MID_TEXELS)
	{
		StoreTexel(threadIdx + THREADS, midOrigin, midAcc1);
	}
	GroupMemoryBarrierWithGroupSync();

	if (id.x >= Size.x || id.y >= Size.y)
	{
		return;
	}

	float acc[MAX_PAIR_CHANNELS];
	[unroll] for (uint oc = 0; oc < MAX_PAIR_CHANNELS; ++oc)
	{
		acc[oc] = oc < OutChannels ? (float)Weights[SecondBiasOffset + oc] : 0.0f;
	}

	const uint winX = gtid.x + 1 - secondR;
	const uint winY = gtid.y + 1 - secondR;
	for (uint m = 0; m < MidChannels; ++m)
	{
		[unroll] for (uint ky = 0; ky < MAX_KERNEL; ++ky)
		{
			[unroll] for (uint kx = 0; kx < MAX_KERNEL; ++kx)
			{
				if (ky < SecondKernel && kx < SecondKernel)
				{
					const float v = gMid[m * MID_TEXELS + (winY + ky) * MID_DIM + (winX + kx)];
					[unroll] for (uint oc = 0; oc < MAX_PAIR_CHANNELS; ++oc)
					{
						if (oc < OutChannels)
						{
							const uint w = SecondWeightOffset + ((oc * MidChannels + m) * SecondKernel + ky) * SecondKernel + kx;
							acc[oc] += v * (float)Weights[w];
						}
					}
				}
			}
		}
	}

	[unroll] for (uint oc = 0; oc < MAX_PAIR_CHANNELS; ++oc)
	{
		if (oc < OutChannels)
		{
			float v = acc[oc];
			if (SecondActivation == 1 && v < 0.0f)
			{
				v = 0.0f;
			}
			OutMap[(oc * Size.y + id.y) * Size.x + id.x] = v;
		}
	}
}
