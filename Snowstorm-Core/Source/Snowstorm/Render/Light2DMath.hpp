#pragma once

#include "Snowstorm/Components/Light2DComponent.hpp"
#include "Snowstorm/Render/SpriteBatch.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace Snowstorm
{
	struct Light2DDraw
	{
		Light2DType Type = Light2DType::Point;
		glm::vec3 Position{0.0f};
		glm::vec3 Color{1.0f};
		float Intensity = 1.0f;
		float Radius = 0.0f;
		float Falloff = 1.0f;
		uint32_t Sequence = 0; // orders the lights, so the set that survives the cap is stable across frames
	};

	struct Light2DRect
	{
		glm::vec2 Min{0.0f};
		glm::vec2 Max{0.0f};
	};

	struct Light2DFrame
	{
		glm::vec3 Ambient{0.0f};         // sum of Color * Intensity over the global lights
		std::vector<Light2DDraw> Points; // visible point lights, at most the cap, in Sequence order
		uint32_t Dropped = 0;            // visible point lights past the cap
	};

	// MUST match Light2DInstance in Light2D.vert.hlsl field for field (std430).
	struct Light2DInstance
	{
		glm::vec4 PositionRadius{0.0f}; // xyz world position, w radius
		glm::vec4 ColorFalloff{0.0f};   // rgb colour times intensity, w falloff exponent
	};
	static_assert(sizeof(Light2DInstance) == 32, "Light2DInstance layout must match Light2D.vert.hlsl");

	[[nodiscard]] inline std::vector<Light2DInstance> BuildLight2DInstances(const std::vector<Light2DDraw>& points)
	{
		std::vector<Light2DInstance> out;
		out.reserve(points.size());
		for (const Light2DDraw& light : points)
		{
			out.push_back({glm::vec4(light.Position, light.Radius), glm::vec4(light.Color * light.Intensity, light.Falloff)});
		}
		return out;
	}

	// The light buffer's size along one axis: the sprite target's size times the scale, at least one pixel.
	// A scale outside [0.25, 1] is clamped, and NaN reads as 1.
	[[nodiscard]] inline uint32_t Light2DBufferExtent(const uint32_t targetExtent, const float scale)
	{
		const float s = std::isnan(scale) ? 1.0f : std::clamp(scale, 0.25f, 1.0f);
		return std::max(1u, static_cast<uint32_t>(std::ceil(static_cast<float>(targetExtent) * s)));
	}

	// (1 - (d/r)^2)^falloff: 1 at the centre with no crease there, 0 from the radius outwards.
	[[nodiscard]] inline float Light2DAttenuation(const float distance, const float radius, const float falloff)
	{
		if (radius <= 0.0f || distance >= radius)
			return 0.0f;
		const float x = std::max(distance, 0.0f) / radius;
		return std::pow(1.0f - x * x, std::max(falloff, 0.01f));
	}

	// World rect a point light can reach.
	[[nodiscard]] inline Light2DRect Light2DBounds(const Light2DDraw& light)
	{
		const glm::vec2 centre{light.Position};
		const glm::vec2 reach{std::max(light.Radius, 0.0f)};
		return {centre - reach, centre + reach};
	}

	// Conservative in the way sprite culling is, because it is the same test on the bounds quad.
	[[nodiscard]] inline bool Light2DIntersectsView(const Light2DDraw& light, const glm::mat4& viewProjection)
	{
		const Light2DRect rect = Light2DBounds(light);
		SpriteDraw quad;
		quad.Transform = glm::translate(glm::mat4(1.0f), glm::vec3(rect.Min, light.Position.z));
		quad.Size = rect.Max - rect.Min;
		quad.Pivot = {0.0f, 0.0f};
		return SpriteIntersectsView(quad, viewProjection);
	}

	// Sums the global lights into the ambient term, drops point lights that cannot show, then caps the rest.
	[[nodiscard]] inline Light2DFrame GatherLights2D(std::vector<Light2DDraw> lights, const glm::mat4& viewProjection,
	                                                 const uint32_t maxPointLights)
	{
		std::sort(lights.begin(), lights.end(), [](const Light2DDraw& a, const Light2DDraw& b)
		          { return a.Sequence < b.Sequence; });

		Light2DFrame frame;
		for (const Light2DDraw& light : lights)
		{
			if (light.Intensity <= 0.0f)
				continue;
			if (light.Type == Light2DType::Global)
				frame.Ambient += light.Color * light.Intensity;
			else if (light.Radius > 0.0f && Light2DIntersectsView(light, viewProjection))
			{
				if (frame.Points.size() < maxPointLights)
					frame.Points.push_back(light);
				else
					++frame.Dropped;
			}
		}
		return frame;
	}
}
