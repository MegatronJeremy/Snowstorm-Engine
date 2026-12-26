#pragma once

#include "Snowstorm/World/World.hpp"

#include <entt/entt.hpp>

namespace Snowstorm
{
	enum class GameViewProblem : uint8_t
	{
		None,
		NoPrimaryCamera,
		SeveralPrimaryCameras
	};

	struct GameViewSelection
	{
		entt::entity Camera = entt::null;
		GameViewProblem Problem = GameViewProblem::None;
	};

	// The camera the game is seen through: the scene's one authored Primary camera. Never the editor's
	// (DoNotSerializeComponent), and never a guess when there are none or several.
	[[nodiscard]] GameViewSelection SelectGameViewCamera(const TrackedRegistry& reg);

	// Points the game's camera at a viewport while the game view is wanted, and hands the viewport back after.
	// It only rewrites CameraTargetComponent and CameraVisibilityComponent, so ResolveViewportCamera stays the
	// one answer for render, gizmos and the fly controller: a Primary camera targeting the viewport wins.
	class GameViewBinding
	{
	public:
		// Call once per frame. Logs a warning when the reason for keeping the editor camera changes.
		GameViewProblem Update(TrackedRegistry& reg, entt::entity viewport, bool wantGameView);

	private:
		void Bind(TrackedRegistry& reg, entt::entity camera, entt::entity viewport);
		void Release(TrackedRegistry& reg);

		entt::entity m_Camera = entt::null;
		UUID m_PreviousViewportUUID{0};
		entt::entity m_PreviousViewport = entt::null;
		uint32_t m_PreviousMask = 0;
		GameViewProblem m_Problem = GameViewProblem::None;
	};
}
