#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

#include <glm/glm.hpp>

#include "Snowstorm/Lighting/LightingUniforms.hpp"

namespace Snowstorm
{
	// The sun as the IBL capture sees it: Lights[0] only, the same source IBLBakePass bakes.
	struct IBLSunKey
	{
		bool Present = false;
		glm::vec3 ToSun = {0, 0, 0};    // unit, surface to sun
		glm::vec3 Radiance = {0, 0, 0}; // Color * Intensity
	};

	inline IBLSunKey MakeIBLSunKey(const LightDataBlock& lights)
	{
		IBLSunKey k;
		if (lights.LightCount <= 0)
			return k;
		const GPUDirectionalLight& sun = lights.Lights[0];
		const float len = glm::length(sun.Direction);
		if (len <= 1e-6f)
			return k;
		k.Present = true;
		k.ToSun = -sun.Direction / len;
		k.Radiance = sun.Color * sun.Intensity;
		return k;
	}

	// The lights the capture bakes from. Excluding the sun keeps its disk and glow out of both cubes, and so
	// out of every indirect term that samples them. The sky pass evaluates the sun analytically and keeps it.
	inline LightDataBlock IBLCaptureLights(LightDataBlock lights, const bool excludeSun)
	{
		if (excludeSun)
			lights.LightCount = 0;
		return lights;
	}

	// Compared against the last BAKED key, never the last frame's, so a slow drift accumulates until it
	// crosses the quantum instead of being swallowed in per-frame steps.
	inline bool SunNeedsRebake(const IBLSunKey& baked, const IBLSunKey& now, float quantumDeg, float radianceRelTol)
	{
		if (baked.Present != now.Present)
			return true;
		if (!now.Present)
			return false;

		const float cosQuantum = std::cos(glm::radians(std::max(quantumDeg, 0.0f)));
		const float cosDelta = glm::clamp(glm::dot(baked.ToSun, now.ToSun), -1.0f, 1.0f);
		if (cosDelta < cosQuantum)
			return true;

		const float ref = std::max(glm::length(baked.Radiance), 1e-6f);
		return glm::length(now.Radiance - baked.Radiance) > radianceRelTol * ref;
	}

	// Degrees between two sun directions; 0 when either is absent.
	inline float SunAngleDeg(const IBLSunKey& a, const IBLSunKey& b)
	{
		if (!a.Present || !b.Present)
			return 0.0f;
		return glm::degrees(std::acos(glm::clamp(glm::dot(a.ToSun, b.ToSun), -1.0f, 1.0f)));
	}

	// What a GPU bake has to do. The BRDF LUT does not depend on the environment, so only the first bake
	// computes it; the .ssibl cache is keyed on one exact sun, so only the first bake reads back and saves
	// (a continuous sun would otherwise write a ~1.6 MB file per distinct angle).
	struct IBLBakePlan
	{
		bool BakeBRDFLut = true;
		bool Persist = true;
	};

	inline IBLBakePlan PlanIBLBake(bool outputsAlreadyBaked)
	{
		return {.BakeBRDFLut = !outputsAlreadyBaked, .Persist = !outputsAlreadyBaked};
	}

	// PumpCacheSave ticks between arming the IBL readback and mapping its buffers. The readback is submitted
	// at the end of arming frame N, which also pumps once, and frame N + framesInFlight is the first whose
	// BeginFrame waits on frame N's fence.
	constexpr int IBLCacheSaveTicks(const uint32_t framesInFlight)
	{
		return static_cast<int>(framesInFlight) + 1;
	}

	// Which of the two output map sets a bake writes, and when. A re-bake never touches the published set, so
	// frames in flight keep sampling it and nothing has to drain the GPU. The set it does write was published
	// until the previous bake, so it (and the shared env cube) is free only once that bake's frame has retired:
	// framesInFlight ticks later.
	struct IBLOutputRing
	{
		bool Filled = false; // the Front set holds a bake
		uint32_t Front = 0;
		uint32_t FramesSincePublish = 0;

		uint32_t WriteSlot() const { return Filled ? 1u - Front : 0u; }
		bool CanWrite(uint32_t framesInFlight) const { return !Filled || FramesSincePublish >= framesInFlight; }

		void Publish()
		{
			Front = WriteSlot();
			Filled = true;
			FramesSincePublish = 0;
		}

		// Once per rendered frame. Saturates so a long session cannot wrap back below framesInFlight.
		void Tick()
		{
			if (FramesSincePublish < std::numeric_limits<uint32_t>::max())
				++FramesSincePublish;
		}
	};

	// Running cost of re-bakes after the first bake: the CPU time each one takes to set up, and what triggered it.
	struct IBLRebakeStats
	{
		int Count = 0;
		int SunTriggered = 0;
		double TotalCpuMs = 0.0;
		double MaxCpuMs = 0.0;

		void Record(double cpuMs, bool sunTriggered)
		{
			++Count;
			SunTriggered += sunTriggered ? 1 : 0;
			TotalCpuMs += cpuMs;
			MaxCpuMs = std::max(MaxCpuMs, cpuMs);
		}

		double MeanCpuMs() const { return Count > 0 ? TotalCpuMs / Count : 0.0; }
	};
}
