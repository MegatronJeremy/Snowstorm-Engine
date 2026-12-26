#pragma once

#include "Snowstorm/Systems/LoadProgress.hpp"

#include <array>
#include <cstdint>

namespace Snowstorm
{
	// What a loading overlay shows this frame: the bars still in progress, in draw order. Host-independent,
	// so the editor's ImGui overlay and a future runtime one draw the same rows.
	struct LoadingStatus
	{
		struct Bar
		{
			const char* Label = "";
			LoadProgress Progress;
		};

		std::array<Bar, 2> Bars{};
		uint32_t Count = 0;

		[[nodiscard]] bool Visible() const { return Count > 0; }
	};

	// Shaders come first: on a cold cache they gate whether anything can draw at all. A bar appears only
	// while its own count is pending and a high-water total was recorded.
	[[nodiscard]] constexpr LoadingStatus MakeLoadingStatus(
	    const uint32_t shadersPending, const uint32_t shadersTotal, const uint32_t assetsPending, const uint32_t assetsTotal)
	{
		LoadingStatus s;
		const auto add = [&s](const char* label, const uint32_t pending, const uint32_t total)
		{
			if (pending == 0)
				return;
			const LoadProgress p = MakeLoadProgress(pending, total);
			if (p.Total == 0)
				return;
			s.Bars[s.Count++] = {label, p};
		};
		add("Compiling shaders...", shadersPending, shadersTotal);
		add("Loading assets...", assetsPending, assetsTotal);
		return s;
	}
}
