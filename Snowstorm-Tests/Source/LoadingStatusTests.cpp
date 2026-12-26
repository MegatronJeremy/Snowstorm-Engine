#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "Snowstorm/Systems/LoadingStatus.hpp"

#include <string>

using namespace Snowstorm;

TEST_CASE("LoadingStatus is hidden when nothing is pending", "[assets]")
{
	REQUIRE_FALSE(MakeLoadingStatus(0, 5, 0, 9).Visible());
}

TEST_CASE("LoadingStatus draws shaders above assets", "[assets]")
{
	const LoadingStatus s = MakeLoadingStatus(1, 4, 6, 12);
	REQUIRE(s.Count == 2);
	REQUIRE(std::string(s.Bars[0].Label).find("shaders") != std::string::npos);
	REQUIRE(s.Bars[0].Progress.Done == 3);
	REQUIRE(std::string(s.Bars[1].Label).find("assets") != std::string::npos);
	REQUIRE(s.Bars[1].Progress.Fraction == Catch::Approx(0.5f));
}

TEST_CASE("LoadingStatus shows only the bar that is pending", "[assets]")
{
	const LoadingStatus s = MakeLoadingStatus(0, 4, 2, 2);
	REQUIRE(s.Count == 1);
	REQUIRE(std::string(s.Bars[0].Label).find("assets") != std::string::npos);
}

TEST_CASE("LoadingStatus skips a pending bar with no recorded total", "[assets]")
{
	REQUIRE_FALSE(MakeLoadingStatus(0, 0, 3, 0).Visible());
}
