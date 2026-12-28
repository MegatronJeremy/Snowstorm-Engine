#include <catch2/catch_test_macros.hpp>

#include "Snowstorm/Systems/SpriteResolveRule.hpp"

using namespace Snowstorm;

namespace
{
	SpriteResolveAction Decide(const uint64_t handle, const uint64_t resolvedFrom, const bool view)
	{
		return DecideSpriteResolve(AssetHandle{handle}, AssetHandle{resolvedFrom}, view);
	}
}

TEST_CASE("Texture 0 leaves a game-bound view alone", "[sprite]")
{
	REQUIRE(Decide(0, 0, true) == SpriteResolveAction::None);
	REQUIRE(Decide(0, 0, false) == SpriteResolveAction::None);
}

TEST_CASE("A texture without a view resolves", "[sprite]")
{
	REQUIRE(Decide(5, 0, false) == SpriteResolveAction::Resolve);
}

TEST_CASE("A resolved sprite is stable until Texture changes", "[sprite]")
{
	REQUIRE(Decide(5, 5, true) == SpriteResolveAction::None);
	REQUIRE(Decide(6, 5, true) == SpriteResolveAction::Resolve);
}

TEST_CASE("A recorded source whose view is gone resolves again", "[sprite]")
{
	REQUIRE(Decide(5, 5, false) == SpriteResolveAction::Resolve);
}

TEST_CASE("Clearing Texture drops only a system-set view", "[sprite]")
{
	REQUIRE(Decide(0, 5, true) == SpriteResolveAction::Drop);
}

TEST_CASE("A game view over a Texture is replaced by the resolve", "[sprite]")
{
	REQUIRE(Decide(5, 0, true) == SpriteResolveAction::Resolve);
}
