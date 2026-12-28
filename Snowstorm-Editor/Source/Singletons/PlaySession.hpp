#pragma once

#include "Snowstorm/Input/InputStateSingleton.hpp"
#include "Snowstorm/World/SimulationStateSingleton.hpp"

#include <string>

namespace Snowstorm
{
	// Ends play without Stop's restore, for when the scene it would restore is being replaced. The snapshot
	// has to go too: a later Stop would bring the old scene back under the new scene's path.
	inline void AbandonPlay(SimulationStateSingleton& sim, InputStateSingleton& input, bool& wasPlaying,
	                        std::string& snapshot)
	{
		sim.Current = SimulationStateSingleton::Mode::Edit;
		input.GameCaptured = false;
		wasPlaying = false;
		snapshot.clear();
	}
}
