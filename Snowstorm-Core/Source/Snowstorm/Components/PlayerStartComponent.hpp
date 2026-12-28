#pragma once

namespace Snowstorm
{
	// Where possessed play begins when the scene authors no camera of its own, as Unreal's PlayerStart and a
	// spawn-point empty in Unity do. The pose is the entity's TransformComponent (see SelectSpawnPose).
	struct PlayerStartComponent
	{
		// Disabled starts are ignored. The field also keeps the type non-empty: entt returns void from get<T>()
		// for a zero-field struct, which the TrackedRegistry accessors cannot bind.
		bool Enabled = true;
	};
}
