#pragma once

#include "Snowstorm/Math/Math.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

// Content-driven 2D light (#345): emissive texels light the scene and solid texels block them. The GPU path is
// Light2DGIPass (jump flood, then a per-pixel march of a few rays). This is its CPU mirror, so the parts that
// are pure math are tested without a device. A change to Radiance2D*.frag.hlsl is a change here too.
namespace Snowstorm
{
	// MUST match the constants of the same names in Radiance2DTrace.frag.hlsl.
	inline constexpr uint32_t kRadianceMaxSteps = 64;    // march steps per ray
	inline constexpr uint32_t kRadianceSurfaceDepth = 8; // texels a ray may leave the solid it starts in

	struct RadianceImage
	{
		uint32_t Width = 0;
		uint32_t Height = 0;
		std::vector<glm::vec4> Texels; // rgb emitted radiance, a solid coverage

		RadianceImage(const uint32_t width, const uint32_t height)
		    : Width(width), Height(height), Texels(static_cast<size_t>(width) * height, glm::vec4(0.0f))
		{
		}

		[[nodiscard]] bool Contains(const glm::ivec2 p) const
		{
			return p.x >= 0 && p.y >= 0 && p.x < static_cast<int>(Width) && p.y < static_cast<int>(Height);
		}
		[[nodiscard]] glm::vec4& At(const glm::ivec2 p) { return Texels[static_cast<size_t>(p.y) * Width + p.x]; }
		[[nodiscard]] const glm::vec4& At(const glm::ivec2 p) const { return Texels[static_cast<size_t>(p.y) * Width + p.x]; }
	};

	[[nodiscard]] inline bool RadianceEmits(const glm::vec4& t)
	{
		return t.r > 0.0f || t.g > 0.0f || t.b > 0.0f;
	}
	// What a ray stops at.
	[[nodiscard]] inline bool RadianceOccupied(const glm::vec4& t)
	{
		return t.a > 0.5f || RadianceEmits(t);
	}

	// Jump lengths of the flood: half the larger power-of-two extent down to 1, then 1 again ("JFA+1"), which
	// repairs most of the plain algorithm's wrong seeds.
	[[nodiscard]] inline std::vector<uint32_t> JumpFloodSteps(const uint32_t width, const uint32_t height)
	{
		uint32_t extent = 1;
		while (extent < std::max(width, height))
			extent *= 2;

		std::vector<uint32_t> steps;
		for (uint32_t step = extent / 2; step >= 1; step /= 2)
			steps.push_back(step);
		steps.push_back(1);
		return steps;
	}

	// The seed of `previous` nearest to the pixel's centre among the pixel and its eight neighbours `step` apart.
	[[nodiscard]] inline glm::vec3 NearestSeed(const RadianceImage& image, const std::vector<glm::vec3>& previous,
	                                           const glm::ivec2 pixel, const uint32_t step)
	{
		const glm::vec2 centre = glm::vec2(pixel) + 0.5f;
		glm::vec3 best{0.0f};
		for (int n = 0; n < 9; ++n)
		{
			const glm::ivec2 q = pixel + glm::ivec2(n % 3 - 1, n / 3 - 1) * static_cast<int>(step);
			if (!image.Contains(q))
				continue;
			const glm::vec3 seed = previous[static_cast<size_t>(q.y) * image.Width + q.x];
			if (seed.z > 0.0f &&
			    (best.z == 0.0f || glm::distance(glm::vec2(seed), centre) < glm::distance(glm::vec2(best), centre)))
				best = seed;
		}
		return best;
	}

	// Per texel: xy the centre of the nearest occupied texel, z 1 when there is one.
	[[nodiscard]] inline std::vector<glm::vec3> JumpFlood(const RadianceImage& image)
	{
		const int w = static_cast<int>(image.Width);
		const int count = w * static_cast<int>(image.Height);
		std::vector<glm::vec3> field(image.Texels.size(), glm::vec3(0.0f));
		for (int i = 0; i < count; ++i)
			if (RadianceOccupied(image.Texels[i]))
				field[i] = {static_cast<float>(i % w) + 0.5f, static_cast<float>(i / w) + 0.5f, 1.0f};

		for (const uint32_t step : JumpFloodSteps(image.Width, image.Height))
		{
			const std::vector<glm::vec3> previous = field;
			for (int i = 0; i < count; ++i)
				field[i] = NearestSeed(image, previous, {i % w, i / w}, step);
		}
		return field;
	}

	// How far along the ray to start marching. A ray that starts inside a plain solid first walks out of it, so a
	// wall's surface receives light while nothing behind a thicker wall does.
	[[nodiscard]] inline float SurfaceExit(const RadianceImage& image, const glm::vec2 origin, const glm::vec2 direction)
	{
		const glm::vec4& start = image.At(glm::ivec2(origin));
		if (!RadianceOccupied(start) || RadianceEmits(start))
			return 0.0f;
		for (uint32_t i = 1; i < kRadianceSurfaceDepth; ++i)
		{
			const glm::ivec2 texel{glm::floor(origin + direction * static_cast<float>(i))};
			if (!image.Contains(texel) || !RadianceOccupied(image.At(texel)) || RadianceEmits(image.At(texel)))
				return static_cast<float>(i);
		}
		return static_cast<float>(kRadianceSurfaceDepth);
	}

	// The radiance a ray from `origin` (in texels) along the unit `direction` arrives with: that of the first
	// occupied texel, black for a plain solid or nothing before the edge of the image.
	[[nodiscard]] inline glm::vec3 MarchRadiance(const RadianceImage& image, const std::vector<glm::vec3>& field,
	                                             const glm::vec2 origin, const glm::vec2 direction)
	{
		float t = SurfaceExit(image, origin, direction);
		for (uint32_t i = 0; i < kRadianceMaxSteps; ++i)
		{
			const glm::ivec2 texel{glm::floor(origin + direction * t)};
			if (!image.Contains(texel))
				break;
			const glm::vec4& value = image.At(texel);
			if (RadianceOccupied(value))
				return glm::vec3(value);
			const glm::vec3 seed = field[static_cast<size_t>(texel.y) * image.Width + texel.x];
			if (seed.z == 0.0f)
				break; // nothing anywhere to hit
			// The field is measured between texel centres: the ray and the seed's surface are each up to half
			// a diagonal from theirs.
			const float distance = glm::distance(glm::vec2(seed), glm::vec2(texel) + 0.5f);
			t += std::max(distance - 1.414f, 0.5f);
		}
		return glm::vec3(0.0f);
	}

	// Interleaved gradient noise (Jimenez), the per-pixel rotation of the ray fan.
	[[nodiscard]] inline float RadianceJitter(const glm::vec2 pixel)
	{
		return glm::fract(52.9829189f * glm::fract(glm::dot(pixel, glm::vec2(0.06711056f, 0.00583715f))));
	}

	// Mean radiance over `rays` directions at the centre of `pixel`. An emitting texel reads its own.
	[[nodiscard]] inline glm::vec3 GatherRadiance(const RadianceImage& image, const std::vector<glm::vec3>& field,
	                                              const glm::ivec2 pixel, const uint32_t rays)
	{
		const glm::vec4& own = image.At(pixel);
		if (RadianceEmits(own))
			return glm::vec3(own);

		const glm::vec2 origin = glm::vec2(pixel) + 0.5f;
		const float jitter = RadianceJitter(origin);
		glm::vec3 sum{0.0f};
		for (uint32_t k = 0; k < rays; ++k)
		{
			const float angle = (static_cast<float>(k) + jitter) / static_cast<float>(rays) * 6.28318530718f;
			sum += MarchRadiance(image, field, origin, {std::cos(angle), std::sin(angle)});
		}
		return sum / static_cast<float>(std::max(rays, 1u));
	}
}
