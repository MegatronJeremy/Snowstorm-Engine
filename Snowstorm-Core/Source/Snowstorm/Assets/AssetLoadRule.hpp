#pragma once

#include <cstddef>
#include <cstdint>

namespace Snowstorm::AssetLoadRule
{
	// Whether to finalize entry `next` of a batch; the rest is re-queued and stays in flight. The frame's
	// first entry ignores the budget, so an upload that costs more than the budget still drains.
	[[nodiscard]] constexpr bool CanFinalizeNext(const size_t next, const size_t batchSize, const size_t doneThisFrame,
	                                             const double elapsedMs, const double budgetMs)
	{
		return next < batchSize && (doneThisFrame == 0 || elapsedMs < budgetMs);
	}

	// A failed entry is still drained (it leaves the in-flight set) but never reaches the GPU.
	[[nodiscard]] constexpr bool ShouldFinalize(const bool cpuLoadSucceeded)
	{
		return cpuLoadSucceeded;
	}

	// Entries re-queued past the budget remain in flight, so they count until actually finalized.
	[[nodiscard]] constexpr uint32_t PendingCount(const size_t inFlightMeshes, const size_t inFlightTextures)
	{
		return static_cast<uint32_t>(inFlightMeshes + inFlightTextures);
	}

	// The progress high-water mark restarts only once nothing of either kind is in flight.
	[[nodiscard]] constexpr bool ShouldResetPendingTotal(const size_t inFlightMeshes, const size_t inFlightTextures)
	{
		return inFlightMeshes == 0 && inFlightTextures == 0;
	}

	// A key sitting in a completed queue decoded fine and waits for the main-thread upload; any other is still on a worker.
	[[nodiscard]] constexpr const char* StageName(const bool inCompletedQueue)
	{
		return inCompletedQueue ? "decoded, awaiting GPU upload" : "on a worker";
	}

	// Slot 0 is untextured; every other slot is real unless it is still a placeholder.
	[[nodiscard]] constexpr bool IsSlotResident(const uint32_t slot, const bool stillPlaceholder)
	{
		return slot == 0 || !stillPlaceholder;
	}
}
