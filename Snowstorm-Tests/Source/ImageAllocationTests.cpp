#include <catch2/catch_test_macros.hpp>

#include "Snowstorm/Render/ImageAllocation.hpp"

using namespace Snowstorm;

TEST_CASE("Dedicated image memory routing", "[vulkan][alloc]")
{
	SECTION("large render targets get their own block")
	{
		REQUIRE(UsesDedicatedImageMemory(true, kMinDedicatedAllocationSize));
		REQUIRE(UsesDedicatedImageMemory(true, 1920ull * 1080 * 8));
	}
	SECTION("small storage images share a block")
	{
		REQUIRE_FALSE(UsesDedicatedImageMemory(true, 32ull * 32 * 6 * 8));
		REQUIRE_FALSE(UsesDedicatedImageMemory(true, 128ull * 128 * 6 * 8));
		REQUIRE_FALSE(UsesDedicatedImageMemory(true, kMinDedicatedAllocationSize - 1));
	}
	SECTION("sampled textures are always left to VMA")
	{
		REQUIRE_FALSE(UsesDedicatedImageMemory(false, 64ull * 1024 * 1024));
	}
}
