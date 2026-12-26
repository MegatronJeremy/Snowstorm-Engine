#include "GameViewCamera.hpp"

#include "Snowstorm/Components/CameraComponent.hpp"
#include "Snowstorm/Components/CameraTargetComponent.hpp"
#include "Snowstorm/Components/DoNotSerializeComponent.hpp"
#include "Snowstorm/Components/IDComponent.hpp"
#include "Snowstorm/Components/TransformComponent.hpp"
#include "Snowstorm/Components/VisibilityComponents.hpp"
#include "Snowstorm/Core/Log.hpp"

namespace Snowstorm
{
	GameViewSelection SelectGameViewCamera(const TrackedRegistry& reg)
	{
		GameViewSelection selection{entt::null, GameViewProblem::NoPrimaryCamera};
		for (const entt::entity e : reg.view<const CameraComponent>())
		{
			if (!reg.Read<CameraComponent>(e).Primary || reg.any_of<DoNotSerializeComponent>(e))
			{
				continue;
			}
			if (selection.Camera != entt::null)
			{
				return {entt::null, GameViewProblem::SeveralPrimaryCameras};
			}
			selection = {e, GameViewProblem::None};
		}
		return selection;
	}

	GameViewProblem GameViewBinding::Update(TrackedRegistry& reg, const entt::entity viewport, const bool wantGameView)
	{
		const GameViewSelection selection = wantGameView ? SelectGameViewCamera(reg) : GameViewSelection{};

		if (selection.Camera != m_Camera)
		{
			Release(reg);
			if (selection.Camera != entt::null)
			{
				Bind(reg, selection.Camera, viewport);
			}
		}

		if (selection.Problem != m_Problem)
		{
			m_Problem = selection.Problem;
			if (m_Problem == GameViewProblem::NoPrimaryCamera)
			{
				SS_CORE_WARN("Play: the scene has no Primary camera, so the viewport keeps the editor camera. "
				             "Mark one camera Primary.");
			}
			else if (m_Problem == GameViewProblem::SeveralPrimaryCameras)
			{
				SS_CORE_WARN("Play: the scene has several Primary cameras, so the viewport keeps the editor camera. "
				             "Leave exactly one Primary.");
			}
		}
		return m_Problem;
	}

	void GameViewBinding::Bind(TrackedRegistry& reg, const entt::entity camera, const entt::entity viewport)
	{
		const bool hadTarget = reg.any_of<CameraTargetComponent>(camera);
		m_PreviousViewportUUID = hadTarget ? reg.Read<CameraTargetComponent>(camera).TargetViewportUUID : UUID{0};
		m_PreviousViewport = hadTarget ? reg.Read<CameraTargetComponent>(camera).TargetViewportEntity : entt::null;
		m_Camera = camera;

		reg.Ensure<TransformComponent>(camera);
		reg.Ensure<CameraTargetComponent>(camera);
		auto& target = reg.Write<CameraTargetComponent>(camera);
		target.TargetViewportUUID = reg.Read<IDComponent>(viewport).Id;
		target.TargetViewportEntity = viewport;

		reg.Ensure<CameraVisibilityComponent>(camera);
		m_PreviousMask = reg.Read<CameraVisibilityComponent>(camera).Mask;
		// Written even when unchanged: VisibilitySystem re-culls on a changed mask, not on a changed target.
		reg.Write<CameraVisibilityComponent>(camera).Mask = Visibility::Game;
	}

	void GameViewBinding::Release(TrackedRegistry& reg)
	{
		// The camera is gone when Stop restored the scene or another scene was opened.
		if (m_Camera != entt::null && reg.valid(m_Camera) &&
		    reg.all_of<CameraTargetComponent, CameraVisibilityComponent>(m_Camera))
		{
			auto& target = reg.Write<CameraTargetComponent>(m_Camera);
			target.TargetViewportUUID = m_PreviousViewportUUID;
			target.TargetViewportEntity = m_PreviousViewport;
			reg.Write<CameraVisibilityComponent>(m_Camera).Mask = m_PreviousMask;
		}
		m_Camera = entt::null;
	}
}
