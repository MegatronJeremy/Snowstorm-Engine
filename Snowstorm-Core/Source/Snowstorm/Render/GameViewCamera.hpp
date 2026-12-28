#pragma once

#include "Snowstorm/Utility/UUID.hpp"
#include "Snowstorm/World/World.hpp"

#include <entt/entt.hpp>

namespace Snowstorm
{
	// For possessed play in a scene without a Primary camera: creates one at SelectSpawnPose, with the editor
	// camera's pose as the fallback and its lens. The entity is ordinary scene content, so Stop drops it with
	// the rest of the play world. Returns entt::null when the scene already has a Primary camera.
	entt::entity SpawnPlayCameraIfNone(World& world, entt::entity editorCamera);

	// Points the scene's Primary camera (FindScenePrimaryCamera) at a viewport while the game view is wanted, and
	// hands the viewport back after. It only rewrites CameraTargetComponent and CameraVisibilityComponent, so
	// ResolveViewportCamera stays the one answer for render, gizmos and the fly controller.
	class GameViewBinding
	{
	public:
		// Call once per frame. True while a game camera holds the viewport.
		bool Update(TrackedRegistry& reg, entt::entity viewport, bool wantGameView);

	private:
		struct CameraTarget
		{
			entt::entity Camera = entt::null;
			UUID ViewportUUID{0};
			entt::entity Viewport = entt::null;
			uint32_t Mask = 0;
		};

		// Applies the target and returns the one it replaced.
		static CameraTarget Retarget(TrackedRegistry& reg, const CameraTarget& target);
		static void Restore(TrackedRegistry& reg, CameraTarget& saved);

		void Bind(TrackedRegistry& reg, entt::entity camera, entt::entity viewport);
		void Release(TrackedRegistry& reg);

		CameraTarget m_Game;   // what the bound camera pointed at before
		CameraTarget m_Editor; // the editor camera's target, parked so it cannot show through a camera cut
		bool m_WarnedNoCamera = false;
	};
}
