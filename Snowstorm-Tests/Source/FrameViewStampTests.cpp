#include <catch2/catch_test_macros.hpp>

#include "Snowstorm/Render/FrameViewStamp.hpp"

using namespace Snowstorm;

TEST_CASE("A camera stamp carries the pose and the route frame of the same camera", "[quality][camera-path]")
{
	TransformComponent transform;
	transform.Position = {1.0f, 2.0f, 3.0f};
	transform.Rotation = {0.1f, 0.2f, 0.0f};
	CameraPathComponent path;
	path.Frame = 61;
	path.Started = true;

	RendererService::FrameViewInfo view{};
	StampCameraView(view, &transform, &path);

	CHECK(view.CameraPosition == transform.Position);
	CHECK(view.CameraRotation == transform.Rotation);
	CHECK(view.PathFrame == 61);
	CHECK(view.PathActive);
}

TEST_CASE("A camera off the route is stamped without a route frame", "[quality][camera-path]")
{
	TransformComponent transform;
	transform.Position = {4.0f, 5.0f, 6.0f};

	RendererService::FrameViewInfo view{};
	StampCameraView(view, &transform, nullptr);

	CHECK(view.CameraPosition == transform.Position);
	CHECK_FALSE(view.PathActive);
}
