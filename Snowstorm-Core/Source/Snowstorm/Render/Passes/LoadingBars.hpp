#pragma once

#include "Snowstorm/Systems/LoadingBarLayout.hpp"

namespace Snowstorm
{
	class CommandContext;

	// Records the bars into the current render pass. It only clears rectangles, so it draws while every
	// shader is still compiling, which is when a cold boot needs it.
	void DrawLoadingBars(CommandContext& ctx, const LoadingBarLayout& layout);
}
