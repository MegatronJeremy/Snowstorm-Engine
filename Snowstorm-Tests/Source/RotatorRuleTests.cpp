#include <catch2/catch_test_macros.hpp>

#include "Snowstorm/Math/CameraPathPlayback.hpp"
#include "Snowstorm/Systems/RotatorMath.hpp"

#include <cstdint>

using namespace Snowstorm;

TEST_CASE("RotatorTickDue advances once per clock value when fixed-step", "[rotator]")
{
	constexpr uint64_t first = UINT64_MAX;
	CHECK(RotatorTickDue(true, 0, first));
	CHECK_FALSE(RotatorTickDue(true, 7, 7));
	CHECK(RotatorTickDue(true, 8, 7));
	// Free-running: every call advances, even on a repeated clock value.
	CHECK(RotatorTickDue(false, 7, 7));
}

TEST_CASE("Props at a route frame do not depend on how long the scene took to load", "[rotator][path]")
{
	const auto ticksAtRouteFrame = [](const uint64_t loadFrames, const uint64_t routeFrame, const int freezeFrame)
	{
		CameraPathComponent path;
		uint64_t last = UINT64_MAX;
		int ticks = 0;
		for (uint64_t frame = 1; frame <= loadFrames + routeFrame; ++frame)
		{
			AdvanceCameraPath(path, true, frame >= loadFrames, frame, freezeFrame, 0.0f);
			const uint64_t clock = RotatorClock(true, &path, frame);
			if (RotatorTickDue(true, clock, last))
			{
				last = clock;
				++ticks;
			}
		}
		return ticks;
	};

	CHECK(ticksAtRouteFrame(20, 120, -1) == 121);
	CHECK(ticksAtRouteFrame(480, 120, -1) == 121);
	// The frozen reference replays to the same state and stays there.
	CHECK(ticksAtRouteFrame(300, 900, 120) == 121);
}

TEST_CASE("RotatorClock follows the renderer without a fixed-step route", "[rotator]")
{
	CameraPathComponent path;
	path.Frame = 5;
	CHECK(RotatorClock(true, nullptr, 42) == 42);
	CHECK(RotatorClock(false, &path, 42) == 42);
	CHECK(RotatorClock(true, &path, 42) == 5);
}

TEST_CASE("RotatorSkipsEntity skips only the gizmo-held entity", "[rotator]")
{
	const auto a = static_cast<entt::entity>(1);
	const auto b = static_cast<entt::entity>(2);
	CHECK(RotatorSkipsEntity(a, a));
	CHECK_FALSE(RotatorSkipsEntity(a, b));
	CHECK_FALSE(RotatorSkipsEntity(a, entt::null));
	CHECK_FALSE(RotatorSkipsEntity(entt::null, entt::null));
}
