#include "SpriteResolveSystem.hpp"

#include "Snowstorm/Assets/AssetManagerSingleton.hpp"
#include "Snowstorm/Components/SpriteComponent.hpp"
#include "Snowstorm/Systems/SpriteResolveRule.hpp"

#include <unordered_set>

namespace Snowstorm
{
	namespace
	{
		// The two textures of a sprite, each with the view it resolves into and the asset that view came from.
		struct SpriteSlot
		{
			AssetHandle SpriteComponent::* Handle;
			Ref<TextureView> SpriteComponent::* View;
			AssetHandle SpriteComponent::* ResolvedFrom;
		};

		constexpr SpriteSlot kSlots[] = {
		    {&SpriteComponent::Texture, &SpriteComponent::View, &SpriteComponent::ResolvedFrom},
		    {&SpriteComponent::Emissive, &SpriteComponent::EmissiveView, &SpriteComponent::EmissiveResolvedFrom},
		};
	}

	void SpriteResolveSystem::Execute(Timestep)
	{
		auto& reg = m_World->GetRegistry();
		auto& assets = SingletonView<AssetManagerSingleton>();

		std::unordered_set<entt::entity> dirty;
		for (const entt::entity e : InitView<SpriteComponent>())
			dirty.insert(e);
		for (const entt::entity e : ChangedView<SpriteComponent>())
			dirty.insert(e);

		for (const entt::entity e : dirty)
		{
			if (!reg.valid(e) || !reg.any_of<SpriteComponent>(e))
			{
				continue;
			}
			for (const SpriteSlot& slot : kSlots)
			{
				const SpriteComponent& sprite = reg.Read<SpriteComponent>(e);
				switch (DecideSpriteResolve(sprite.*slot.Handle, sprite.*slot.ResolvedFrom, sprite.*slot.View != nullptr))
				{
				case SpriteResolveAction::None:
					break;
				case SpriteResolveAction::Drop:
				{
					SpriteComponent& w = reg.Write<SpriteComponent>(e);
					(w.*slot.View).reset();
					w.*slot.ResolvedFrom = AssetHandle{0};
					break;
				}
				case SpriteResolveAction::Resolve:
				{
					// Async: a stable placeholder slot now, rewritten in place when the decode lands.
					SpriteComponent& w = reg.Write<SpriteComponent>(e);
					w.*slot.View = assets.GetSpriteTextureViewAsync(w.*slot.Handle);
					w.*slot.ResolvedFrom = w.*slot.Handle;
					break;
				}
				}
			}
		}

		// A finished async load moves the cache entry from the placeholder view to the real one (same bindless
		// slot). Follow it: the placeholder's texture is 1x1, and the atlas Rect needs the real size.
		for (const entt::entity e : View<const SpriteComponent>())
		{
			for (const SpriteSlot& slot : kSlots)
			{
				const SpriteComponent& sprite = reg.Read<SpriteComponent>(e);
				const AssetHandle handle = sprite.*slot.Handle;
				if (handle == 0 || sprite.*slot.ResolvedFrom != handle || !(sprite.*slot.View))
				{
					continue;
				}
				if (Ref<TextureView> current = assets.GetSpriteTextureViewAsync(handle); current && current != sprite.*slot.View)
				{
					reg.Write<SpriteComponent>(e).*slot.View = std::move(current);
				}
			}
		}
	}

	void SpriteResolveSystem::DeclareAccess(SystemAccess& a) const
	{
		a.WriteComponents<SpriteComponent>().WriteResources<AssetManagerSingleton>().ReadResources<TrackingMapResource>();
	}
}
