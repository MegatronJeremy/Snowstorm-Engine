#pragma once

#include "Snowstorm/ECS/System.hpp"

#include <cstdint>

namespace Snowstorm
{
	// Advances the TransformComponent rotation of every entity with a RotatorComponent each frame.
	// Runs in SystemPhase::Logic. Simulation: only ticks in Play mode (RunsInEditMode == false), so
	// authored transforms stay put while editing and the gizmo doesn't fight the animation.
	//
	// A pure per-entity system: Execute uses System::ParallelForEach<Write<Transform>, Read<Rotator>>
	// so the loop is data-parallel across JobSystem workers (the DOTS IJobEntity model). See System.hpp.
	class RotatorSystem final : public System
	{
	public:
		explicit RotatorSystem(const WorldRef world)
		    : System(world)
		{
		}

		void Execute(Timestep ts) override;
		void DeclareAccess(SystemAccess& a) const override;

		[[nodiscard]] bool RunsInEditMode() const override { return false; }

		// The per-entity advance, split from Execute so it runs without an Application (Execute reads the
		// renderer's frame counter through the service manager). `gizmoHeld` is skipped.
		void Apply(float dt, entt::entity gizmoHeld);

	private:
		// Clock value the rotation was last advanced on: the frame index of a fixed-step camera route when
		// there is one (held at 0 before it starts), otherwise the renderer's frame counter. Rotation must
		// advance once per RENDERED frame, not once per loop iteration, or a capture's props sit at a
		// different angle than the frame index implies. UINT64_MAX so the first tick always runs.
		uint64_t m_LastFrame = UINT64_MAX;
	};
}
