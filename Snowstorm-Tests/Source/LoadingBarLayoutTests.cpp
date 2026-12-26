#include <catch2/catch_test_macros.hpp>

#include "Snowstorm/Systems/LoadingBarLayout.hpp"

using namespace Snowstorm;

TEST_CASE("Loading bar layout is empty when nothing is pending", "[assets]")
{
	REQUIRE(LayoutLoadingBars(MakeLoadingStatus(0, 0, 0, 0), 1920, 1080).Count == 0);
}

TEST_CASE("Loading bars sit centred above the bottom margin, shaders on top", "[assets]")
{
	const LoadingBarLayout l = LayoutLoadingBars(MakeLoadingStatus(3, 4, 6, 12), 1920, 1080);
	REQUIRE(l.Count == 2);

	const auto& shaders = l.Bars[0];
	const auto& assets = l.Bars[1];
	REQUIRE(shaders.Track.Width == 768);
	REQUIRE(shaders.Track.X == (1920 - 768) / 2);
	REQUIRE(shaders.Track.Height == 6);
	REQUIRE(shaders.Track.Y + shaders.Track.Height < assets.Track.Y);
	REQUIRE(assets.Track.Y + assets.Track.Height == 1080 - 1080 / 20);
	REQUIRE(shaders.Fill.Width == 192);
	REQUIRE(assets.Fill.Width == 384);
}

TEST_CASE("A lone loading bar takes the bottom slot with an empty fill at the start", "[assets]")
{
	const LoadingBarLayout l = LayoutLoadingBars(MakeLoadingStatus(0, 0, 5, 5), 1280, 720);
	REQUIRE(l.Count == 1);
	REQUIRE(l.Bars[0].Track.Y + l.Bars[0].Track.Height == 720 - 720 / 20);
	REQUIRE(l.Bars[0].Fill.Width == 0);
}

TEST_CASE("Loading bars stay inside small targets or are dropped", "[assets]")
{
	const LoadingStatus status = MakeLoadingStatus(1, 2, 1, 2);
	for (uint32_t width = 0; width <= 64; ++width)
	{
		for (uint32_t height = 0; height <= 64; ++height)
		{
			const LoadingBarLayout l = LayoutLoadingBars(status, width, height);
			for (uint32_t i = 0; i < l.Count; ++i)
			{
				const auto& track = l.Bars[i].Track;
				REQUIRE(track.Width > 0);
				REQUIRE(track.X + track.Width <= width);
				REQUIRE(track.Y + track.Height <= height);
				REQUIRE(l.Bars[i].Fill.Width <= track.Width);
			}
		}
	}
	REQUIRE(LayoutLoadingBars(status, 1920, 0).Count == 0);
}
