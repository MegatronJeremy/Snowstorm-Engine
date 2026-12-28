#pragma once

#include "Snowstorm/Components/SpriteComponent.hpp"

namespace Snowstorm
{
	enum class SpriteResolveAction : uint8_t
	{
		None,
		Drop,
		Resolve
	};

	// Handle 0 never touches a view game code assigned: only a view the system itself set (resolvedFrom != 0) is dropped.
	inline SpriteResolveAction DecideSpriteResolve(const AssetHandle handle, const AssetHandle resolvedFrom, const bool hasView)
	{
		if (handle == 0)
			return resolvedFrom != 0 ? SpriteResolveAction::Drop : SpriteResolveAction::None;
		if (resolvedFrom == handle && hasView)
			return SpriteResolveAction::None;
		return SpriteResolveAction::Resolve;
	}
}
