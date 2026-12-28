#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "Snowstorm/Render/Light2DMath.hpp"

#include <glm/ext/matrix_clip_space.hpp>

using namespace Snowstorm;
using Catch::Approx;

namespace
{
	// x in [-8, 8], y in [-4.5, 4.5].
	const glm::mat4 kView = glm::ortho(-8.0f, 8.0f, -4.5f, 4.5f, -10.0f, 10.0f);

	Light2DDraw MakeLight(const float x, const float y, const float radius, const uint32_t sequence = 0)
	{
		Light2DDraw d;
		d.Position = {x, y, 0.0f};
		d.Radius = radius;
		d.Sequence = sequence;
		return d;
	}
}

TEST_CASE("2D light attenuation runs from 1 at the centre to 0 at the radius", "[light2d]")
{
	CHECK(Light2DAttenuation(0.0f, 4.0f, 1.0f) == Approx(1.0f));
	CHECK(Light2DAttenuation(2.0f, 4.0f, 1.0f) == Approx(0.75f));
	CHECK(Light2DAttenuation(2.0f, 4.0f, 2.0f) == Approx(0.5625f));
	CHECK(Light2DAttenuation(4.0f, 4.0f, 1.0f) == 0.0f);
	CHECK(Light2DAttenuation(9.0f, 4.0f, 1.0f) == 0.0f);
}

TEST_CASE("2D light attenuation survives degenerate inputs", "[light2d]")
{
	CHECK(Light2DAttenuation(0.0f, 0.0f, 1.0f) == 0.0f);
	CHECK(Light2DAttenuation(0.0f, -1.0f, 1.0f) == 0.0f);
	// A zero or negative exponent must not light the rim or blow up towards it.
	CHECK(Light2DAttenuation(4.0f, 4.0f, 0.0f) == 0.0f);
	CHECK(Light2DAttenuation(3.999f, 4.0f, -5.0f) <= 1.0f);
}

TEST_CASE("2D light bounds are the square around the radius", "[light2d]")
{
	const Light2DRect r = Light2DBounds(MakeLight(2.0f, -1.0f, 3.0f));
	CHECK(r.Min == glm::vec2{-1.0f, -4.0f});
	CHECK(r.Max == glm::vec2{5.0f, 2.0f});
}

TEST_CASE("2D lights are culled by their reach, not their centre", "[light2d]")
{
	CHECK(Light2DIntersectsView(MakeLight(0.0f, 0.0f, 1.0f), kView));
	CHECK(Light2DIntersectsView(MakeLight(10.0f, 0.0f, 3.0f), kView)); // centre outside, reach inside
	CHECK_FALSE(Light2DIntersectsView(MakeLight(10.0f, 0.0f, 1.0f), kView));
	CHECK_FALSE(Light2DIntersectsView(MakeLight(-10.0f, 0.0f, 1.0f), kView));
	CHECK_FALSE(Light2DIntersectsView(MakeLight(0.0f, 7.0f, 1.0f), kView));
	CHECK_FALSE(Light2DIntersectsView(MakeLight(0.0f, -7.0f, 1.0f), kView));
	CHECK(Light2DIntersectsView(MakeLight(0.0f, 0.0f, 100.0f), kView)); // covers the whole view
}

TEST_CASE("Global 2D lights add up to the ambient term and ignore view and cap", "[light2d]")
{
	Light2DDraw a = MakeLight(100.0f, 100.0f, 0.0f);
	a.Type = Light2DType::Global;
	a.Color = {1.0f, 0.5f, 0.0f};
	a.Intensity = 0.5f;
	Light2DDraw b = a;
	b.Color = {0.0f, 0.0f, 1.0f};
	b.Intensity = 0.25f;

	const Light2DFrame f = GatherLights2D({a, b}, kView, 0);
	CHECK(f.Ambient.r == Approx(0.5f));
	CHECK(f.Ambient.g == Approx(0.25f));
	CHECK(f.Ambient.b == Approx(0.25f));
	CHECK(f.Points.empty());
	CHECK(f.Dropped == 0u);
}

TEST_CASE("2D lights that cannot show take no slot", "[light2d]")
{
	Light2DDraw off = MakeLight(0.0f, 0.0f, 1.0f, 0);
	off.Intensity = 0.0f;
	const Light2DFrame f = GatherLights2D({off, MakeLight(0.0f, 0.0f, 0.0f, 1), MakeLight(50.0f, 0.0f, 1.0f, 2), MakeLight(0.0f, 0.0f, 1.0f, 3)}, kView, 1);
	REQUIRE(f.Points.size() == 1);
	CHECK(f.Points[0].Sequence == 3u);
	CHECK(f.Dropped == 0u);
}

TEST_CASE("The 2D light cap keeps the same lights whatever order they arrive in", "[light2d]")
{
	const Light2DFrame f = GatherLights2D({MakeLight(0.0f, 0.0f, 1.0f, 5), MakeLight(1.0f, 0.0f, 1.0f, 2), MakeLight(2.0f, 0.0f, 1.0f, 9)}, kView, 2);
	REQUIRE(f.Points.size() == 2);
	CHECK(f.Points[0].Sequence == 2u);
	CHECK(f.Points[1].Sequence == 5u);
	CHECK(f.Dropped == 1u);
}

TEST_CASE("2D light instances fold intensity into the colour", "[render][light2d]")
{
	Light2DDraw light;
	light.Position = {1.0f, 2.0f, 3.0f};
	light.Color = {1.0f, 0.5f, 0.25f};
	light.Intensity = 2.0f;
	light.Radius = 4.0f;
	light.Falloff = 1.5f;

	const auto instances = BuildLight2DInstances({light});
	REQUIRE(instances.size() == 1);
	CHECK(instances[0].PositionRadius == glm::vec4{1.0f, 2.0f, 3.0f, 4.0f});
	CHECK(instances[0].ColorFalloff == glm::vec4{2.0f, 1.0f, 0.5f, 1.5f});
}

TEST_CASE("The 2D light buffer extent is clamped and never empty", "[render][light2d]")
{
	CHECK(Light2DBufferExtent(1920, 1.0f) == 1920);
	CHECK(Light2DBufferExtent(1920, 0.5f) == 960);
	CHECK(Light2DBufferExtent(3, 0.5f) == 2);
	CHECK(Light2DBufferExtent(100, 0.0f) == 25);
	CHECK(Light2DBufferExtent(100, 4.0f) == 100);
	CHECK(Light2DBufferExtent(100, std::nanf("")) == 100);
	CHECK(Light2DBufferExtent(0, 1.0f) == 1);
}
