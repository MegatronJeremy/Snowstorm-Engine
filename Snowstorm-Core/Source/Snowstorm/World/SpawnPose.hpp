#pragma once

#include "Snowstorm/World/World.hpp"

#include <glm/vec3.hpp>

namespace Snowstorm
{
	struct TransformComponent;

	struct SpawnPose
	{
		glm::vec3 Position{0.0f};
		glm::vec3 Rotation{0.0f}; // radians, as in TransformComponent
		bool FromPlayerStart = false;
	};

	// The pose of the scene's enabled PlayerStart, or `fallback` (the editor camera, Unreal's "current camera
	// location") when there is none. With several, the lowest entity UUID wins, so the choice survives a save
	// and reload, which does not preserve registry order.
	[[nodiscard]] SpawnPose SelectSpawnPose(const TrackedRegistry& reg, const TransformComponent& fallback);
}
