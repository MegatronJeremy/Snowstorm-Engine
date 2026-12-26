#pragma once

#include "Snowstorm/Systems/LoadingStatus.hpp"

#include <algorithm>
#include <array>
#include <cstdint>

namespace Snowstorm
{
	// Where a host without a UI library draws LoadingStatus: textless bars, centred along the bottom edge,
	// in the status's order from top to bottom. Pixels, origin top left.
	struct LoadingBarLayout
	{
		struct Rect
		{
			uint32_t X = 0;
			uint32_t Y = 0;
			uint32_t Width = 0;
			uint32_t Height = 0;
		};

		struct Bar
		{
			Rect Track;
			Rect Fill; // Width is 0 until the first item is done
		};

		std::array<Bar, 2> Bars{};
		uint32_t Count = 0;
	};

	// Every rectangle lies inside the target. A target too small for the stack (a minimized window) gets none.
	[[nodiscard]] constexpr LoadingBarLayout LayoutLoadingBars(const LoadingStatus& status, const uint32_t targetWidth,
	                                                           const uint32_t targetHeight)
	{
		LoadingBarLayout layout;
		const uint32_t width = targetWidth * 2 / 5;
		const uint32_t height = std::max(targetHeight / 180, 4u);
		const uint32_t margin = targetHeight / 20;
		const uint32_t pitch = height * 2;
		if (status.Count == 0 || width == 0 || targetHeight < margin + status.Count * pitch)
			return layout;

		const uint32_t x = (targetWidth - width) / 2;
		const uint32_t top = targetHeight - margin - status.Count * pitch + height;
		for (uint32_t i = 0; i < status.Count; ++i)
		{
			const uint32_t y = top + i * pitch;
			const float fraction = std::clamp(status.Bars[i].Progress.Fraction, 0.0f, 1.0f);
			const auto filled = static_cast<uint32_t>(fraction * static_cast<float>(width));
			layout.Bars[i] = {{x, y, width, height}, {x, y, filled, height}};
		}
		layout.Count = status.Count;
		return layout;
	}
}
