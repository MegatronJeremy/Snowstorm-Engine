#pragma once

#include "Snowstorm/Math/Math.hpp"

#include <cstdint>

namespace Snowstorm
{
	enum class Light2DType : uint8_t
	{
		Point = 0,
		Global = 1 // ambient: no position or shape, so Radius and Falloff are ignored
	};

	// A light for Canvas2D cameras (Unity URP Light2D, Godot PointLight2D). A point light sits at the entity's
	// world x and y. Rotation and scale do not apply.
	struct Light2DComponent
	{
		Light2DType Type = Light2DType::Point;
		glm::vec3 Color{1.0f};
		float Intensity = 1.0f;
		float Radius = 5.0f;  // world units, where the light reaches zero
		float Falloff = 1.0f; // exponent: higher concentrates the light at the centre
	};
}
