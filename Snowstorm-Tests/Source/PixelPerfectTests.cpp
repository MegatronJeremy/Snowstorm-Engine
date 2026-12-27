#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <cmath>

#include "Snowstorm/Render/CameraPixelPerfect.hpp"

using namespace Snowstorm;
using Catch::Approx;

TEST_CASE("PixelPerfectScale is the largest integer that fits both axes", "[render][pixelperfect]")
{
	CHECK(PixelPerfectScale(1920, 1080, 320, 180) == 6);
	CHECK(PixelPerfectScale(1920, 1080, 640, 360) == 3);
	// The tighter axis decides: 1000/320 = 3.1, 1080/180 = 6.
	CHECK(PixelPerfectScale(1000, 1080, 320, 180) == 3);
	CHECK(PixelPerfectScale(1919, 1079, 320, 180) == 5);
}

TEST_CASE("PixelPerfectScale never drops below 1", "[render][pixelperfect]")
{
	CHECK(PixelPerfectScale(200, 100, 320, 180) == 1);
	CHECK(PixelPerfectScale(1920, 1080, 0, 0) == 1);
}

TEST_CASE("PixelPerfectScale with one axis unset follows the other", "[render][pixelperfect]")
{
	CHECK(PixelPerfectScale(1920, 1080, 0, 180) == 6);
	CHECK(PixelPerfectScale(1920, 1080, 480, 0) == 4);
}

TEST_CASE("PixelPerfectOrthographicSize puts a whole number of pixels on each texel", "[render][pixelperfect]")
{
	const float ppu = 16.0f;
	const int scale = 6;
	const float h = 1080.0f;
	const float size = PixelPerfectOrthographicSize(h, ppu, scale);
	CHECK(size == Approx(11.25f));
	// Pixels per world unit on screen = viewport height / size = ppu * scale.
	CHECK(h / size == Approx(ppu * scale));
	CHECK(PixelPerfectOrthographicSize(h, ppu, 0) == Approx(h / ppu));
}

TEST_CASE("SnapToTexel lands on the texel grid", "[render][pixelperfect]")
{
	CHECK(SnapToTexel(0.0f, 16.0f) == Approx(0.0f));
	CHECK(SnapToTexel(0.03f, 16.0f) == Approx(0.0f));
	CHECK(SnapToTexel(0.04f, 16.0f) == Approx(0.0625f));
	CHECK(SnapToTexel(-0.04f, 16.0f) == Approx(-0.0625f));
	CHECK(SnapToTexel(1.0f, 16.0f) == Approx(1.0f));
}

TEST_CASE("SnapToTexel keeps the edges of an odd extent on the grid", "[render][pixelperfect]")
{
	for (const float x : {0.0f, 0.03f, 1.7f, -2.31f})
	{
		const float leftEdgeTexels = SnapToTexel(x, 16.0f, 321) * 16.0f - 160.5f;
		CHECK(leftEdgeTexels == Approx(std::round(leftEdgeTexels)));
	}
	CHECK(SnapToTexel(0.04f, 16.0f, 320) == Approx(0.0625f));
}

TEST_CASE("ComputePixelPerfectFrame fills a viewport that is a multiple of the reference", "[render][pixelperfect]")
{
	const PixelPerfectFrame f = ComputePixelPerfectFrame(1920, 1080, 320, 180);
	CHECK(f.Scale == 6);
	CHECK(f.TargetWidth == 320);
	CHECK(f.TargetHeight == 180);
	CHECK(f.OffsetX == 0);
	CHECK(f.OffsetY == 0);
}

TEST_CASE("ComputePixelPerfectFrame letterboxes the remainder evenly", "[render][pixelperfect]")
{
	const PixelPerfectFrame f = ComputePixelPerfectFrame(1000, 700, 320, 180);
	CHECK(f.Scale == 3);
	CHECK(f.OffsetX == 20);
	CHECK(f.OffsetY == 80);
}

TEST_CASE("ComputePixelPerfectFrame crops centred when the viewport is smaller", "[render][pixelperfect]")
{
	const PixelPerfectFrame f = ComputePixelPerfectFrame(301, 100, 320, 180);
	CHECK(f.Scale == 1);
	CHECK(f.TargetWidth == 320);
	CHECK(f.OffsetX == -10);
	CHECK(f.OffsetY == -40);
}

TEST_CASE("ComputePixelPerfectFrame derives an unset axis as an even texel count", "[render][pixelperfect]")
{
	const PixelPerfectFrame f = ComputePixelPerfectFrame(1925, 1085, 0, 180);
	CHECK(f.Scale == 6);
	CHECK(f.TargetWidth == 320);
	CHECK(f.TargetHeight == 180);
	CHECK(f.OffsetX == 2);
	CHECK(f.OffsetY == 2);
	CHECK(ComputePixelPerfectFrame(1925, 1085, 320, 0).TargetHeight == 180);
}

TEST_CASE("ComputePixelPerfectFrame bounds an absurd reference", "[render][pixelperfect]")
{
	CHECK(ComputePixelPerfectFrame(1920, 1080, 1e9f, 180).TargetWidth == 8192);
	CHECK_FALSE(HasReferenceResolution(0.0f, 0.5f));
	CHECK(HasReferenceResolution(0.0f, 180.0f));
}

TEST_CASE("ImageRectOf is the upscaled image for a reference camera, else the viewport", "[render][pixelperfect]")
{
	CameraComponent cam;
	cam.Projection = CameraComponent::ProjectionType::Orthographic;
	cam.RenderPath = CameraComponent::RenderPathType::Canvas2D;
	cam.ReferenceResolution = {320.0f, 180.0f};

	// Off until PixelsPerUnit is set.
	CameraImageRect rect = ImageRectOf(cam, {1000.0f, 700.0f});
	CHECK(rect.Offset.x == 0.0f);
	CHECK(rect.Size.x == 1000.0f);
	CHECK(rect.Size.y == 700.0f);

	cam.PixelsPerUnit = 16.0f;
	rect = ImageRectOf(cam, {1000.0f, 700.0f});
	CHECK(rect.Offset.x == 20.0f);
	CHECK(rect.Offset.y == 80.0f);
	CHECK(rect.Size.x == 960.0f);
	CHECK(rect.Size.y == 540.0f);

	// An odd remainder puts the extra row on top: 161 letterbox rows are 81 above and 80 below.
	rect = ImageRectOf(cam, {1000.0f, 701.0f});
	CHECK(rect.Offset.y == 81.0f);
	CHECK(rect.Size.y == 540.0f);

	// Cropped, 79 rows too many: 39 are cut above and 40 below.
	rect = ImageRectOf(cam, {301.0f, 101.0f});
	CHECK(rect.Offset.x == -10.0f);
	CHECK(rect.Offset.y == -39.0f);
	CHECK(rect.Size.y == 180.0f);

	cam.RenderPath = CameraComponent::RenderPathType::Scene3D;
	CHECK(ImageRectOf(cam, {1000.0f, 700.0f}).Size.x == 1000.0f);
}
