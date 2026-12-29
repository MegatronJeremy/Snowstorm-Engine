#include "Snowstorm/Render/Light2DRadiance.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <limits>

using namespace Snowstorm;

namespace
{
	constexpr glm::vec4 kLava{2.0f, 0.5f, 0.0f, 0.0f};
	constexpr glm::vec4 kWall{0.0f, 0.0f, 0.0f, 1.0f};

	void Fill(RadianceImage& image, const glm::ivec2 min, const glm::ivec2 max, const glm::vec4& value)
	{
		for (int y = min.y; y < max.y; ++y)
			for (int x = min.x; x < max.x; ++x)
				image.At({x, y}) = value;
	}

	// 64x32: lava along the floor on the left, and optionally a wall 10 texels thick right of it.
	RadianceImage LavaScene(const bool wall)
	{
		RadianceImage image(64, 32);
		Fill(image, {4, 24}, {16, 32}, kLava);
		if (wall)
			Fill(image, {24, 0}, {34, 32}, kWall);
		return image;
	}
}

TEST_CASE("Jump flood steps halve from half the extent and repeat the last", "[Light2D]")
{
	CHECK(JumpFloodSteps(64, 32) == std::vector<uint32_t>{32, 16, 8, 4, 2, 1, 1});
	CHECK(JumpFloodSteps(320, 180) == std::vector<uint32_t>{256, 128, 64, 32, 16, 8, 4, 2, 1, 1});
	CHECK(JumpFloodSteps(1, 1) == std::vector<uint32_t>{1});
}

TEST_CASE("Jump flood finds the nearest occupied texel", "[Light2D]")
{
	RadianceImage image(40, 24);
	image.At({3, 4}) = kLava;
	image.At({30, 20}) = kWall;
	image.At({35, 2}) = kWall;
	Fill(image, {12, 10}, {18, 14}, kWall);
	const std::vector<glm::vec3> field = JumpFlood(image);

	for (int y = 0; y < 24; ++y)
		for (int x = 0; x < 40; ++x)
		{
			const glm::vec2 centre{static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f};
			float nearest = std::numeric_limits<float>::max();
			for (int sy = 0; sy < 24; ++sy)
				for (int sx = 0; sx < 40; ++sx)
					if (RadianceOccupied(image.At({sx, sy})))
						nearest = std::min(nearest, glm::distance(centre, glm::vec2(sx, sy) + 0.5f));
			const glm::vec3 seed = field[y * 40 + x];
			REQUIRE(seed.z == 1.0f);
			CHECK(glm::distance(centre, glm::vec2(seed)) == Catch::Approx(nearest).margin(0.01));
		}
}

TEST_CASE("Lava lights open space, and a wall stops it", "[Light2D]")
{
	const RadianceImage open = LavaScene(false);
	const RadianceImage walled = LavaScene(true);
	const std::vector<glm::vec3> openField = JumpFlood(open);
	const std::vector<glm::vec3> walledField = JumpFlood(walled);

	// Between the lava and the wall the light arrives either way.
	CHECK(GatherRadiance(walled, walledField, {20, 20}, 64).r > 0.0f);
	// Past the wall it arrives only when the wall is not there.
	CHECK(GatherRadiance(open, openField, {48, 20}, 64).r > 0.0f);
	for (int y = 0; y < 32; ++y)
		for (int x = 34; x < 64; ++x)
			CHECK(GatherRadiance(walled, walledField, {x, y}, 32) == glm::vec3(0.0f));
}

TEST_CASE("A wall's lit face receives light and its far side does not", "[Light2D]")
{
	const RadianceImage image = LavaScene(true);
	const std::vector<glm::vec3> field = JumpFlood(image);
	CHECK(GatherRadiance(image, field, {24, 26}, 64).r > 0.0f);
	CHECK(GatherRadiance(image, field, {33, 26}, 64) == glm::vec3(0.0f));
}

TEST_CASE("An emitting texel reads its own radiance and an empty image is dark", "[Light2D]")
{
	const RadianceImage image = LavaScene(false);
	CHECK(GatherRadiance(image, JumpFlood(image), {8, 28}, 16) == glm::vec3(kLava));

	const RadianceImage empty(16, 16);
	CHECK(GatherRadiance(empty, JumpFlood(empty), {8, 8}, 16) == glm::vec3(0.0f));
}
