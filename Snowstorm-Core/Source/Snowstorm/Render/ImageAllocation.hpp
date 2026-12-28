#pragma once

#include <cstdint>

namespace Snowstorm
{
	// Below this size an allocation should share a memory block. It is also the size under which
	// best-practices validation reports a VkDeviceMemory block consumed by a single resource.
	inline constexpr uint64_t kMinDedicatedAllocationSize = 1024 * 1024;

	// Attachments and storage images get their own block for the driver's compression and fast-clear
	// paths, unless they are small (IBL cubes, BRDF LUT). `baseLevelBytes` covers all layers and samples.
	constexpr bool UsesDedicatedImageMemory(const bool renderTarget, const uint64_t baseLevelBytes)
	{
		return renderTarget && baseLevelBytes >= kMinDedicatedAllocationSize;
	}
} // namespace Snowstorm
