#include "SpawnPose.hpp"

#include "Snowstorm/Components/IDComponent.hpp"
#include "Snowstorm/Components/PlayerStartComponent.hpp"
#include "Snowstorm/Components/TransformComponent.hpp"

namespace Snowstorm
{
	SpawnPose SelectSpawnPose(const TrackedRegistry& reg, const TransformComponent& fallback)
	{
		SpawnPose pose{fallback.Position, fallback.Rotation, false};
		uint64_t best = 0;
		for (const entt::entity e : reg.view<const PlayerStartComponent, const TransformComponent, const IDComponent>())
		{
			const uint64_t id = reg.Read<IDComponent>(e).Id.Value();
			if (!reg.Read<PlayerStartComponent>(e).Enabled || (pose.FromPlayerStart && id >= best))
			{
				continue;
			}
			best = id;
			const auto& transform = reg.Read<TransformComponent>(e);
			pose = {transform.Position, transform.Rotation, true};
		}
		return pose;
	}
}
