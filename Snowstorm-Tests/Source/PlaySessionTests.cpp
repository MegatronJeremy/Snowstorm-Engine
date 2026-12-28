#include "Singletons/PlaySession.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace Snowstorm;

TEST_CASE("Abandoning play leaves Edit with nothing for Stop to restore", "[editor][play]")
{
	for (const auto mode : {SimulationStateSingleton::Mode::Play, SimulationStateSingleton::Mode::PlayGame})
	{
		SimulationStateSingleton sim;
		InputStateSingleton input;
		sim.Current = mode;
		input.GameCaptured = true;
		bool wasPlaying = true;
		std::string snapshot = "old scene";

		AbandonPlay(sim, input, wasPlaying, snapshot);

		// Neither the Play edge nor the Stop edge fires on the next frame.
		CHECK_FALSE(sim.IsPlaying());
		CHECK_FALSE(wasPlaying);
		CHECK(snapshot.empty());
		CHECK_FALSE(input.GameCaptured);
	}
}
