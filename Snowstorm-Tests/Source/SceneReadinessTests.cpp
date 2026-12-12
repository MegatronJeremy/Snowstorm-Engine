#include <catch2/catch_test_macros.hpp>

#include "Snowstorm/Systems/SceneReadiness.hpp"

using namespace Snowstorm;

TEST_CASE("SceneReadiness is not ready on the first idle frame", "[assets]")
{
	SceneReadiness r;
	REQUIRE_FALSE(r.Ready());
	REQUIRE_FALSE(r.Update(0, 0));
	REQUIRE(r.Update(0, 0));
}

TEST_CASE("SceneReadiness drops back to loading when work appears", "[assets]")
{
	SceneReadiness r;
	r.Update(0, 0);
	REQUIRE(r.Update(0, 0));
	REQUIRE_FALSE(r.Update(3, 0));
	REQUIRE_FALSE(r.Update(0, 1));
	REQUIRE_FALSE(r.Update(0, 0));
	REQUIRE(r.Update(0, 0));
}

TEST_CASE("SceneReadiness Reset restarts the settle window", "[assets]")
{
	SceneReadiness r;
	r.Update(0, 0);
	r.Update(0, 0);
	r.Reset();
	REQUIRE_FALSE(r.Ready());
}

TEST_CASE("SceneReadiness reports the not-ready to ready edge once", "[assets]")
{
	SceneReadiness r;
	for (uint32_t i = 0; i + 1 < SceneReadiness::kSettleFrames; ++i)
	{
		r.Update(0, 0);
		REQUIRE_FALSE(r.BecameReady());
	}
	r.Update(0, 0);
	REQUIRE(r.BecameReady());
	r.Update(0, 0);
	REQUIRE(r.Ready());
	REQUIRE_FALSE(r.BecameReady());
}

TEST_CASE("SceneReadiness reports the edge again after more work settles", "[assets]")
{
	SceneReadiness r;
	for (uint32_t i = 0; i < SceneReadiness::kSettleFrames; ++i)
		r.Update(0, 0);
	REQUIRE(r.Ready());
	r.Update(3, 0);
	REQUIRE_FALSE(r.Ready());
	REQUIRE_FALSE(r.BecameReady());
	for (uint32_t i = 0; i < SceneReadiness::kSettleFrames; ++i)
		r.Update(0, 0);
	REQUIRE(r.BecameReady());
}

TEST_CASE("SceneReadiness Reset clears the edge", "[assets]")
{
	SceneReadiness r;
	for (uint32_t i = 0; i < SceneReadiness::kSettleFrames; ++i)
		r.Update(0, 0);
	r.Reset();
	REQUIRE_FALSE(r.BecameReady());
	REQUIRE_FALSE(r.Ready());
}
