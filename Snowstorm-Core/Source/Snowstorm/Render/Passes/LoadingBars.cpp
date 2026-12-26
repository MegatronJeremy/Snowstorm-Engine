#include "LoadingBars.hpp"

#include "Snowstorm/Render/CommandContext.hpp"

namespace Snowstorm
{
	void DrawLoadingBars(CommandContext& ctx, const LoadingBarLayout& layout)
	{
		// Display values: the swapchain is UNORM.
		const glm::vec4 kTrack{0.15f, 0.15f, 0.15f, 1.0f};
		const glm::vec4 kFill{0.85f, 0.85f, 0.85f, 1.0f};

		for (uint32_t i = 0; i < layout.Count; ++i)
		{
			const auto& [track, fill] = layout.Bars[i];
			ctx.ClearColorRect(kTrack, track.X, track.Y, track.Width, track.Height);
			if (fill.Width > 0)
			{
				ctx.ClearColorRect(kFill, fill.X, fill.Y, fill.Width, fill.Height);
			}
		}
	}
}
