#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <limits>

#include "Snowstorm/Render/IBLInvalidation.hpp"

using namespace Snowstorm;

namespace
{
	LightDataBlock SunBlock(glm::vec3 direction, glm::vec3 color = {1, 1, 1}, float intensity = 3.0f)
	{
		LightDataBlock b;
		b.LightCount = 1;
		b.Lights[0].Direction = direction;
		b.Lights[0].Color = color;
		b.Lights[0].Intensity = intensity;
		return b;
	}

	glm::vec3 Rotated(float deg)
	{
		const float r = glm::radians(deg);
		return {std::sin(r), -std::cos(r), 0.0f};
	}

	constexpr float kQuantum = 2.0f;
	constexpr float kTol = 0.05f;
}

TEST_CASE("Sun key reads Lights[0] and negates the direction", "[render][ibl]")
{
	const IBLSunKey k = MakeIBLSunKey(SunBlock({0, -2, 0}, {1, 0.5f, 0.25f}, 4.0f));
	REQUIRE(k.Present);
	REQUIRE(k.ToSun.y == 1.0f);
	REQUIRE(k.Radiance.y == 2.0f);
}

TEST_CASE("No lights or a zero direction is no sun", "[render][ibl]")
{
	REQUIRE_FALSE(MakeIBLSunKey(LightDataBlock{}).Present);
	REQUIRE_FALSE(MakeIBLSunKey(SunBlock({0, 0, 0})).Present);
}

TEST_CASE("Sun movement under the quantum does not re-bake, over it does", "[render][ibl]")
{
	const IBLSunKey baked = MakeIBLSunKey(SunBlock(Rotated(0)));
	REQUIRE_FALSE(SunNeedsRebake(baked, MakeIBLSunKey(SunBlock(Rotated(1.5f))), kQuantum, kTol));
	REQUIRE(SunNeedsRebake(baked, MakeIBLSunKey(SunBlock(Rotated(2.5f))), kQuantum, kTol));
}

TEST_CASE("Drift accumulates against the baked key", "[render][ibl]")
{
	const IBLSunKey baked = MakeIBLSunKey(SunBlock(Rotated(0)));
	bool fired = false;
	for (int step = 1; step <= 10 && !fired; ++step)
		fired = SunNeedsRebake(baked, MakeIBLSunKey(SunBlock(Rotated(0.5f * static_cast<float>(step)))), kQuantum, kTol);
	REQUIRE(fired);
}

TEST_CASE("Sun colour and intensity re-bake past the relative tolerance", "[render][ibl]")
{
	const IBLSunKey baked = MakeIBLSunKey(SunBlock(Rotated(0), {1, 1, 1}, 3.0f));
	REQUIRE_FALSE(SunNeedsRebake(baked, MakeIBLSunKey(SunBlock(Rotated(0), {1, 1, 1}, 3.1f)), kQuantum, kTol));
	REQUIRE(SunNeedsRebake(baked, MakeIBLSunKey(SunBlock(Rotated(0), {1, 1, 1}, 4.0f)), kQuantum, kTol));
	REQUIRE(SunNeedsRebake(baked, MakeIBLSunKey(SunBlock(Rotated(0), {1, 0.5f, 0.2f}, 3.0f)), kQuantum, kTol));
}

TEST_CASE("Sun appearing or disappearing re-bakes", "[render][ibl]")
{
	const IBLSunKey none = MakeIBLSunKey(LightDataBlock{});
	const IBLSunKey sun = MakeIBLSunKey(SunBlock(Rotated(0)));
	REQUIRE(SunNeedsRebake(none, sun, kQuantum, kTol));
	REQUIRE(SunNeedsRebake(sun, none, kQuantum, kTol));
	REQUIRE_FALSE(SunNeedsRebake(none, none, kQuantum, kTol));
}

TEST_CASE("Excluding the sun leaves the capture without one, and toggling it re-bakes", "[render][ibl]")
{
	const LightDataBlock lights = SunBlock(Rotated(0));
	const IBLSunKey with = MakeIBLSunKey(IBLCaptureLights(lights, false));
	const IBLSunKey without = MakeIBLSunKey(IBLCaptureLights(lights, true));
	REQUIRE(with.Present);
	REQUIRE_FALSE(without.Present);
	REQUIRE(SunNeedsRebake(with, without, kQuantum, kTol));
	REQUIRE(SunNeedsRebake(without, with, kQuantum, kTol));
	REQUIRE_FALSE(SunNeedsRebake(without, MakeIBLSunKey(IBLCaptureLights(SunBlock(Rotated(90)), true)), kQuantum, kTol));
}

TEST_CASE("Quantum 0 re-bakes on any direction change", "[render][ibl]")
{
	const IBLSunKey baked = MakeIBLSunKey(SunBlock(Rotated(0)));
	REQUIRE(SunNeedsRebake(baked, MakeIBLSunKey(SunBlock(Rotated(0.1f))), 0.0f, kTol));
	REQUIRE_FALSE(SunNeedsRebake(baked, baked, 0.0f, kTol));
}

TEST_CASE("SunAngleDeg measures the angle between two suns and is 0 without one", "[ibl]")
{
	const IBLSunKey a = MakeIBLSunKey(SunBlock(Rotated(0)));
	REQUIRE(SunAngleDeg(a, MakeIBLSunKey(SunBlock(Rotated(2.5f)))) == Catch::Approx(2.5f).margin(1e-3f));
	REQUIRE(SunAngleDeg(a, a) == Catch::Approx(0.0f).margin(1e-3f));
	REQUIRE(SunAngleDeg(a, IBLSunKey{}) == 0.0f);
}

TEST_CASE("IBLRebakeStats accumulates count, mean and max CPU time", "[ibl]")
{
	IBLRebakeStats s;
	REQUIRE(s.MeanCpuMs() == 0.0);
	s.Record(2.0, true);
	s.Record(6.0, false);
	REQUIRE(s.Count == 2);
	REQUIRE(s.SunTriggered == 1);
	REQUIRE(s.MeanCpuMs() == Catch::Approx(4.0));
	REQUIRE(s.MaxCpuMs == Catch::Approx(6.0));
}

TEST_CASE("IBL bake plan: only the first bake computes the LUT and persists", "[ibl]")
{
	const IBLBakePlan first = PlanIBLBake(false);
	CHECK(first.BakeBRDFLut);
	CHECK(first.Persist);

	const IBLBakePlan later = PlanIBLBake(true);
	CHECK_FALSE(later.BakeBRDFLut);
	CHECK_FALSE(later.Persist);
}

// PumpCacheSave runs once per frame from the arming frame on and maps when the countdown reaches 0. Frame j's
// BeginFrame waits on the fence of frame j - framesInFlight, the slot it reuses, so the map frame must be
// exactly the one that waits on the arming frame's fence: earlier reads zeros, later only delays the save.
TEST_CASE("IBL cache save maps on the frame that waits the readback's fence", "[ibl]")
{
	constexpr uint32_t kArmFrame = 10;
	for (uint32_t framesInFlight = 1; framesInFlight <= 4; ++framesInFlight)
	{
		int countdown = IBLCacheSaveTicks(framesInFlight);
		uint32_t mapFrame = kArmFrame;
		while (--countdown > 0)
		{
			++mapFrame;
		}
		CHECK(mapFrame - framesInFlight == kArmFrame);
	}
}

TEST_CASE("IBL output ring: the first bake writes set 0 without waiting", "[ibl]")
{
	IBLOutputRing ring;
	CHECK(ring.CanWrite(3));
	CHECK(ring.WriteSlot() == 0);
	ring.Publish();
	CHECK(ring.Front == 0);
	CHECK(ring.WriteSlot() == 1);
}

// The set a re-bake writes was published until the previous bake, so frames recorded before that bake may
// still sample it until framesInFlight frames have begun since.
TEST_CASE("IBL output ring: a re-bake waits framesInFlight ticks and alternates sets", "[ibl]")
{
	for (uint32_t framesInFlight = 1; framesInFlight <= 4; ++framesInFlight)
	{
		IBLOutputRing ring;
		ring.Publish();
		for (uint32_t bake = 0; bake < 4; ++bake)
		{
			for (uint32_t tick = 0; tick < framesInFlight; ++tick)
			{
				CHECK_FALSE(ring.CanWrite(framesInFlight));
				ring.Tick();
			}
			REQUIRE(ring.CanWrite(framesInFlight));
			const uint32_t written = ring.WriteSlot();
			CHECK(written != ring.Front);
			ring.Publish();
			CHECK(ring.Front == written);
		}
	}
}

TEST_CASE("IBL output ring: the tick count saturates", "[ibl]")
{
	IBLOutputRing ring;
	ring.Publish();
	ring.FramesSincePublish = std::numeric_limits<uint32_t>::max();
	ring.Tick();
	CHECK(ring.CanWrite(3));
}
