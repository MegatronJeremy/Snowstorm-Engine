#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

namespace Snowstorm::Neural
{
	// Pure, GPU-free reference implementations of the neural-upscaler primitives (#47). These define the
	// EXACT math the compute shaders must reproduce — the shader is validated against this, and a Catch2 test
	// pins this against hand-computed cases. Everything here is host-side and header-only so it is trivially
	// unit-testable with no Vulkan/GPU dependency.
	//
	// Tensor layout convention (matches PyTorch, so exported weights map 1:1):
	//   - Feature maps are CHW: index (c, y, x) at c*H*W + y*W + x, row-major within each channel plane.
	//   - Conv weights are [outC][inC][kH][kW]: index oc*(inC*kH*kW) + ic*(kH*kW) + ky*kW + kx.
	//   - Bias is [outC].
	// Convolution is "same" padding (output H,W == input H,W), stride 1, zero padding at borders — the
	// standard configuration for a post-upsample SR refiner where every layer preserves spatial size.

	enum class Activation : uint32_t
	{
		None = 0,
		ReLU = 1,
	};

	inline float ApplyActivation(const float v, const Activation act)
	{
		switch (act)
		{
		case Activation::ReLU:
			return v > 0.0f ? v : 0.0f;
		case Activation::None:
			break;
		}
		return v;
	}

	// A CHW feature map with explicit dimensions. Data size must be Channels*Height*Width.
	struct FeatureMap
	{
		uint32_t Channels = 0;
		uint32_t Height = 0;
		uint32_t Width = 0;
		std::vector<float> Data; // CHW, size = Channels*Height*Width

		[[nodiscard]] float At(const uint32_t c, const uint32_t y, const uint32_t x) const
		{
			return Data[(static_cast<size_t>(c) * Height + y) * Width + x];
		}
		float& At(const uint32_t c, const uint32_t y, const uint32_t x)
		{
			return Data[(static_cast<size_t>(c) * Height + y) * Width + x];
		}
	};

	// One convolution layer's parameters. Weights is [outC][inC][kH][kW] flattened; Bias is [outC].
	struct ConvLayer
	{
		uint32_t InChannels = 0;
		uint32_t OutChannels = 0;
		uint32_t KernelSize = 3; // square kernel, odd (1 or 3)
		Activation Act = Activation::None;
		std::vector<float> Weights; // size = OutChannels*InChannels*KernelSize*KernelSize
		std::vector<float> Bias;    // size = OutChannels
	};

	// Reference "same"-padded, stride-1 2D convolution + bias + activation. Output has OutChannels channels and
	// the same H,W as the input. Border pixels see zero-padded neighbours (standard). This is the oracle the
	// NeuralConv.comp.hlsl shader must match bit-for-bit (within float tolerance).
	inline FeatureMap Conv2DReference(const FeatureMap& in, const ConvLayer& layer)
	{
		const uint32_t H = in.Height, W = in.Width;
		const uint32_t kR = layer.KernelSize / 2; // radius (kernel is odd)

		FeatureMap out;
		out.Channels = layer.OutChannels;
		out.Height = H;
		out.Width = W;
		out.Data.assign(static_cast<size_t>(layer.OutChannels) * H * W, 0.0f);

		for (uint32_t oc = 0; oc < layer.OutChannels; ++oc)
		{
			const float bias = oc < layer.Bias.size() ? layer.Bias[oc] : 0.0f;
			for (uint32_t y = 0; y < H; ++y)
			{
				for (uint32_t x = 0; x < W; ++x)
				{
					float acc = bias;
					for (uint32_t ic = 0; ic < layer.InChannels; ++ic)
					{
						for (uint32_t ky = 0; ky < layer.KernelSize; ++ky)
						{
							const int sy = static_cast<int>(y) + static_cast<int>(ky) - static_cast<int>(kR);
							if (sy < 0 || sy >= static_cast<int>(H))
							{
								continue; // zero padding
							}
							for (uint32_t kx = 0; kx < layer.KernelSize; ++kx)
							{
								const int sx = static_cast<int>(x) + static_cast<int>(kx) - static_cast<int>(kR);
								if (sx < 0 || sx >= static_cast<int>(W))
								{
									continue; // zero padding
								}
								const float iv = in.At(ic, static_cast<uint32_t>(sy), static_cast<uint32_t>(sx));
								const size_t wIdx = ((static_cast<size_t>(oc) * layer.InChannels + ic) * layer.KernelSize + ky) * layer.KernelSize + kx;
								acc += iv * layer.Weights[wIdx];
							}
						}
					}
					out.At(oc, y, x) = ApplyActivation(acc, layer.Act);
				}
			}
		}
		return out;
	}

	// Oracle for NeuralConvAdd.comp.hlsl, the last conv fused with the residual add: out = base + conv(in) over
	// the first 3 channels of base. The fused kernel must match the unfused conv-then-add chain.
	inline FeatureMap Conv2DResidualReference(const FeatureMap& base, const FeatureMap& in, const ConvLayer& layer)
	{
		FeatureMap out = Conv2DReference(in, layer);
		for (uint32_t c = 0; c < layer.OutChannels && c < base.Channels; ++c)
		{
			for (uint32_t y = 0; y < out.Height; ++y)
			{
				for (uint32_t x = 0; x < out.Width; ++x)
				{
					out.At(c, y, x) += base.At(c, y, x);
				}
			}
		}
		return out;
	}
	// Oracle for a fused conv pair (#101): `second(first(in))` computed per output pixel with the intermediate
	// recomputed over the second layer's footprint and never stored. Outside the image the intermediate is ZERO
	// (the second layer's padding), not first(zero-padded input): applying the first layer at a padded position
	// would feed its bias and activation into the second layer.
	inline FeatureMap Conv2DPairReference(const FeatureMap& in, const ConvLayer& first, const ConvLayer& second)
	{
		const int H = static_cast<int>(in.Height), W = static_cast<int>(in.Width);
		const int r1 = static_cast<int>(first.KernelSize / 2), r2 = static_cast<int>(second.KernelSize / 2);

		const auto firstAt = [&](const uint32_t mc, const int y, const int x)
		{
			float acc = mc < first.Bias.size() ? first.Bias[mc] : 0.0f;
			for (uint32_t ic = 0; ic < first.InChannels; ++ic)
			{
				for (int ky = 0; ky < static_cast<int>(first.KernelSize); ++ky)
				{
					for (int kx = 0; kx < static_cast<int>(first.KernelSize); ++kx)
					{
						const int sy = y + ky - r1, sx = x + kx - r1;
						if (sy < 0 || sy >= H || sx < 0 || sx >= W)
						{
							continue;
						}
						const size_t w = ((static_cast<size_t>(mc) * first.InChannels + ic) * first.KernelSize + ky) * first.KernelSize + kx;
						acc += in.At(ic, sy, sx) * first.Weights[w];
					}
				}
			}
			return ApplyActivation(acc, first.Act);
		};

		FeatureMap out;
		out.Channels = second.OutChannels;
		out.Height = in.Height;
		out.Width = in.Width;
		out.Data.assign(static_cast<size_t>(out.Channels) * H * W, 0.0f);
		for (int y = 0; y < H; ++y)
		{
			for (int x = 0; x < W; ++x)
			{
				for (uint32_t oc = 0; oc < second.OutChannels; ++oc)
				{
					float acc = oc < second.Bias.size() ? second.Bias[oc] : 0.0f;
					for (uint32_t mc = 0; mc < second.InChannels; ++mc)
					{
						for (int ky = 0; ky < static_cast<int>(second.KernelSize); ++ky)
						{
							for (int kx = 0; kx < static_cast<int>(second.KernelSize); ++kx)
							{
								const int sy = y + ky - r2, sx = x + kx - r2;
								if (sy < 0 || sy >= H || sx < 0 || sx >= W)
								{
									continue;
								}
								const size_t w = ((static_cast<size_t>(oc) * second.InChannels + mc) * second.KernelSize + ky) * second.KernelSize + kx;
								acc += firstAt(mc, sy, sx) * second.Weights[w];
							}
						}
					}
					out.At(oc, y, x) = ApplyActivation(acc, second.Act);
				}
			}
		}
		return out;
	}

	// Widest intermediate and output NeuralConvPair.comp.hlsl holds: MUST match its MAX_PAIR_CHANNELS.
	inline constexpr uint32_t kMaxFusedPairChannels = 16;

	// First layer of the pair NeuralConvPair runs for this stack, or nothing. The last layer is never part of a
	// pair: its output feeds the residual add, which `neural.fuse` fuses on its own.
	inline std::optional<size_t> SelectFusedPair(const std::vector<ConvLayer>& layers)
	{
		const auto kernelFits = [](const ConvLayer& l)
		{ return l.KernelSize == 1 || l.KernelSize == 3; };
		for (size_t i = 0; i + 2 < layers.size(); ++i)
		{
			const ConvLayer& first = layers[i];
			const ConvLayer& second = layers[i + 1];
			if (first.OutChannels == second.InChannels && first.OutChannels <= kMaxFusedPairChannels &&
			    second.OutChannels <= kMaxFusedPairChannels && kernelFits(first) && kernelFits(second))
			{
				return i;
			}
		}
		return std::nullopt;
	}
}
