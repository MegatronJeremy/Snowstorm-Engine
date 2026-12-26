#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include "Snowstorm/Render/Neural/NeuralMath.hpp"

using namespace Snowstorm::Neural;
using Catch::Approx;

namespace
{
	// Build a 1-channel HxW feature map from a row-major initializer.
	FeatureMap Make1(const uint32_t h, const uint32_t w, std::vector<float> data)
	{
		FeatureMap f;
		f.Channels = 1;
		f.Height = h;
		f.Width = w;
		f.Data = std::move(data);
		return f;
	}
}

// A 1x1 kernel scales each pixel by the single weight and adds bias — the simplest conv, no neighbourhood.
// Verifies the core accumulate + bias + no-padding path independent of kernel geometry.
TEST_CASE("Conv2D 1x1 kernel is a per-pixel affine map", "[neural][conv]")
{
	const FeatureMap in = Make1(2, 2, {1.0f, 2.0f, 3.0f, 4.0f});
	ConvLayer layer;
	layer.InChannels = 1;
	layer.OutChannels = 1;
	layer.KernelSize = 1;
	layer.Act = Activation::None;
	layer.Weights = {2.0f}; // out = 2*in + bias
	layer.Bias = {0.5f};

	const FeatureMap out = Conv2DReference(in, layer);
	REQUIRE(out.Channels == 1);
	REQUIRE(out.Height == 2);
	REQUIRE(out.Width == 2);
	CHECK(out.At(0, 0, 0) == Approx(2.5f)); // 2*1 + 0.5
	CHECK(out.At(0, 0, 1) == Approx(4.5f)); // 2*2 + 0.5
	CHECK(out.At(0, 1, 0) == Approx(6.5f)); // 2*3 + 0.5
	CHECK(out.At(0, 1, 1) == Approx(8.5f)); // 2*4 + 0.5
}

// 3x3 conv with a known kernel on a 3x3 image, hand-computed at the CENTER (full neighbourhood) and a
// CORNER (zero-padded neighbours) to pin the same-padding border behaviour.
TEST_CASE("Conv2D 3x3 same-padding matches hand computation", "[neural][conv]")
{
	// image:  1 2 3
	//         4 5 6
	//         7 8 9
	const FeatureMap in = Make1(3, 3, {1, 2, 3, 4, 5, 6, 7, 8, 9});

	ConvLayer layer;
	layer.InChannels = 1;
	layer.OutChannels = 1;
	layer.KernelSize = 3;
	layer.Act = Activation::None;
	// Identity-ish kernel: center tap = 1, all others 0 -> output == input. Guards indexing/orientation.
	layer.Weights = {0, 0, 0,
	                 0, 1, 0,
	                 0, 0, 0};
	layer.Bias = {0.0f};

	const FeatureMap id = Conv2DReference(in, layer);
	for (uint32_t y = 0; y < 3; ++y)
	{
		for (uint32_t x = 0; x < 3; ++x)
		{
			CHECK(id.At(0, y, x) == Approx(in.At(0, y, x)));
		}
	}

	// A box-sum kernel (all ones): each output = sum of the 3x3 neighbourhood, zero-padded at borders.
	layer.Weights.assign(9, 1.0f);
	const FeatureMap box = Conv2DReference(in, layer);
	// Center (1,1): sum of all nine = 45.
	CHECK(box.At(0, 1, 1) == Approx(45.0f));
	// Corner (0,0): neighbours above/left are zero-padded -> sum of {0,0,0, 0,1,2, 0,4,5} = 12.
	CHECK(box.At(0, 0, 0) == Approx(12.0f));
	// Corner (2,2): sum of {5,6,0, 8,9,0, 0,0,0} = 28.
	CHECK(box.At(0, 2, 2) == Approx(28.0f));
}

// ReLU clamps negative accumulations to zero; None passes them through.
TEST_CASE("Conv2D activation ReLU clamps negatives", "[neural][conv]")
{
	const FeatureMap in = Make1(1, 1, {1.0f});
	ConvLayer layer;
	layer.InChannels = 1;
	layer.OutChannels = 1;
	layer.KernelSize = 1;
	layer.Weights = {-3.0f};
	layer.Bias = {0.0f};

	layer.Act = Activation::None;
	CHECK(Conv2DReference(in, layer).At(0, 0, 0) == Approx(-3.0f));

	layer.Act = Activation::ReLU;
	CHECK(Conv2DReference(in, layer).At(0, 0, 0) == Approx(0.0f));
}

// Multi-channel: 2 input channels summed into 1 output channel verifies the inner ic accumulation.
TEST_CASE("Conv2D sums across input channels", "[neural][conv]")
{
	FeatureMap in;
	in.Channels = 2;
	in.Height = 1;
	in.Width = 1;
	in.Data = {3.0f /*ch0*/, 5.0f /*ch1*/};

	ConvLayer layer;
	layer.InChannels = 2;
	layer.OutChannels = 1;
	layer.KernelSize = 1;
	layer.Act = Activation::None;
	layer.Weights = {2.0f /*oc0,ic0*/, 10.0f /*oc0,ic1*/};
	layer.Bias = {1.0f};

	// 2*3 + 10*5 + 1 = 57
	CHECK(Conv2DReference(in, layer).At(0, 0, 0) == Approx(57.0f));
}

TEST_CASE("Residual reference matches hand-computed values", "[neural][conv][fuse]")
{
	FeatureMap in;
	in.Channels = 1;
	in.Height = 1;
	in.Width = 1;
	in.Data = {2.0f};
	FeatureMap base;
	base.Channels = 3;
	base.Height = 1;
	base.Width = 1;
	base.Data = {10.0f, 10.0f, 10.0f};

	ConvLayer layer;
	layer.InChannels = 1;
	layer.OutChannels = 3;
	layer.KernelSize = 1;
	layer.Act = Activation::ReLU;
	layer.Weights = {1.0f, -3.0f, 0.5f};
	layer.Bias = {0.0f, 0.0f, 0.25f};

	// conv: 2, relu(-6) = 0, 1.25; the negative is clamped before the add, so channel 1 stays at base.
	const FeatureMap fused = Conv2DResidualReference(base, in, layer);
	CHECK(fused.At(0, 0, 0) == Approx(12.0f));
	CHECK(fused.At(1, 0, 0) == Approx(10.0f));
	CHECK(fused.At(2, 0, 0) == Approx(11.25f));
}

// Consistency of the oracle with Conv2DReference plus an add; the hand-computed case above is the real check.
TEST_CASE("Fused conv+add equals conv then add", "[neural][conv][fuse]")
{
	FeatureMap in;
	in.Channels = 4;
	in.Height = 5;
	in.Width = 6;
	in.Data.resize(static_cast<size_t>(4) * 5 * 6);
	for (size_t i = 0; i < in.Data.size(); ++i)
	{
		in.Data[i] = static_cast<float>((i * 37) % 11) - 5.0f;
	}
	FeatureMap base = in;
	base.Channels = 3;
	base.Data.resize(static_cast<size_t>(3) * 5 * 6);

	ConvLayer layer;
	layer.InChannels = 4;
	layer.OutChannels = 3;
	layer.KernelSize = 3;
	layer.Act = Activation::ReLU;
	layer.Weights.resize(static_cast<size_t>(3) * 4 * 9);
	for (size_t i = 0; i < layer.Weights.size(); ++i)
	{
		layer.Weights[i] = static_cast<float>((i * 13) % 7) * 0.1f - 0.3f;
	}
	layer.Bias = {0.1f, -0.2f, 0.3f};

	const FeatureMap conv = Conv2DReference(in, layer);
	const FeatureMap fused = Conv2DResidualReference(base, in, layer);
	REQUIRE(fused.Channels == 3);
	for (uint32_t c = 0; c < 3; ++c)
	{
		for (uint32_t y = 0; y < 5; ++y)
		{
			for (uint32_t x = 0; x < 6; ++x)
			{
				CHECK(fused.At(c, y, x) == Approx(base.At(c, y, x) + conv.At(c, y, x)));
			}
		}
	}
}

TEST_CASE("Fused conv pair equals two chained convs", "[neural][conv][fuse]")
{
	const auto makeLayer = [](const uint32_t inC, const uint32_t outC, const uint32_t k, const Activation act, const size_t seed)
	{
		ConvLayer l;
		l.InChannels = inC;
		l.OutChannels = outC;
		l.KernelSize = k;
		l.Act = act;
		l.Weights.resize(static_cast<size_t>(outC) * inC * k * k);
		for (size_t i = 0; i < l.Weights.size(); ++i)
		{
			l.Weights[i] = static_cast<float>(((i + seed) * 13) % 7) * 0.1f - 0.3f;
		}
		l.Bias.resize(outC);
		for (uint32_t i = 0; i < outC; ++i)
		{
			l.Bias[i] = 0.4f + 0.1f * static_cast<float>(i); // positive: a bias leaking into the padding would show
		}
		return l;
	};

	FeatureMap in;
	in.Channels = 3;
	in.Height = 5;
	in.Width = 6;
	in.Data.resize(static_cast<size_t>(3) * 5 * 6);
	for (size_t i = 0; i < in.Data.size(); ++i)
	{
		in.Data[i] = static_cast<float>((i * 37) % 11) - 5.0f;
	}

	const ConvLayer first = makeLayer(3, 4, 3, Activation::ReLU, 1);
	const ConvLayer second = makeLayer(4, 3, 3, Activation::None, 5);
	const FeatureMap chained = Conv2DReference(Conv2DReference(in, first), second);
	const FeatureMap fused = Conv2DPairReference(in, first, second);
	REQUIRE(fused.Channels == 3);
	REQUIRE(fused.Data.size() == chained.Data.size());
	for (size_t i = 0; i < chained.Data.size(); ++i)
	{
		CHECK(fused.Data[i] == Approx(chained.Data[i]));
	}

	// 1x1 second layer: the footprint collapses to the pixel itself.
	const ConvLayer point = makeLayer(4, 3, 1, Activation::ReLU, 9);
	const FeatureMap chained1 = Conv2DReference(Conv2DReference(in, first), point);
	const FeatureMap fused1 = Conv2DPairReference(in, first, point);
	for (size_t i = 0; i < chained1.Data.size(); ++i)
	{
		CHECK(fused1.Data[i] == Approx(chained1.Data[i]));
	}
}

TEST_CASE("Fused pair selection takes the first eligible mid-network pair", "[neural][conv][fuse]")
{
	const auto layer = [](const uint32_t inC, const uint32_t outC, const uint32_t k = 3)
	{
		ConvLayer l;
		l.InChannels = inC;
		l.OutChannels = outC;
		l.KernelSize = k;
		return l;
	};

	CHECK(SelectFusedPair({layer(8, 16), layer(16, 16), layer(16, 3)}) == std::optional<size_t>(0));
	CHECK(SelectFusedPair({layer(8, 32), layer(32, 16), layer(16, 16), layer(16, 3)}) == std::optional<size_t>(1));
	// The last layer is never fused, so a two-layer stack has no pair.
	CHECK_FALSE(SelectFusedPair({layer(3, 16), layer(16, 3)}));
	CHECK_FALSE(SelectFusedPair({}));
	// The trainer's default shape (hidden 32, depth 4), temporal and spatial.
	CHECK_FALSE(SelectFusedPair({layer(8, 32), layer(32, 32), layer(32, 32), layer(32, 3)}));
	CHECK_FALSE(SelectFusedPair({layer(3, 32), layer(32, 32), layer(32, 32), layer(32, 3)}));
	// Too wide, unsupported kernel, or mismatched widths.
	CHECK_FALSE(SelectFusedPair({layer(8, 32), layer(32, 16), layer(16, 3)}));
	CHECK_FALSE(SelectFusedPair({layer(8, 16), layer(16, 32), layer(32, 3)}));
	CHECK_FALSE(SelectFusedPair({layer(8, 16, 5), layer(16, 16), layer(16, 3)}));
	CHECK_FALSE(SelectFusedPair({layer(8, 16), layer(8, 16), layer(16, 3)}));
}
