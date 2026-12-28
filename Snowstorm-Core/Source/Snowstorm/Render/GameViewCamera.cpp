#include "GameViewCamera.hpp"

#include "Snowstorm/Components/CameraComponent.hpp"
#include "Snowstorm/Components/CameraTargetComponent.hpp"
#include "Snowstorm/Components/DoNotSerializeComponent.hpp"
#include "Snowstorm/Components/IDComponent.hpp"
#include "Snowstorm/Components/TransformComponent.hpp"
#include "Snowstorm/Components/VisibilityComponents.hpp"
#include "Snowstorm/Core/Log.hpp"
#include "Snowstorm/Render/SceneBounds.hpp"
#include "Snowstorm/World/Entity.hpp"
#include "Snowstorm/World/SpawnPose.hpp"

namespace Snowstorm
{
	entt::entity SpawnPlayCameraIfNone(World& world, const entt::entity editorCamera)
	{
		auto& reg = world.GetRegistry();
		if (FindScenePrimaryCamera(reg) != entt::null)
		{
			return entt::null;
		}

		TransformComponent editorPose;
		CameraComponent lens;
		if (reg.valid(editorCamera))
		{
			if (reg.any_of<TransformComponent>(editorCamera))
			{
				editorPose = reg.Read<TransformComponent>(editorCamera);
			}
			if (reg.any_of<CameraComponent>(editorCamera))
			{
				lens = reg.Read<CameraComponent>(editorCamera);
			}
		}
		lens.Primary = true;

		const SpawnPose pose = SelectSpawnPose(reg, editorPose);
		const entt::entity camera = world.CreateEntity("Player Camera").Handle();
		reg.Ensure<TransformComponent>(camera);
		reg.Ensure<CameraComponent>(camera);
		auto& transform = reg.Write<TransformComponent>(camera);
		transform.Position = pose.Position;
		transform.Rotation = pose.Rotation;
		reg.Write<CameraComponent>(camera) = lens;

		SS_CORE_INFO("Play: no Primary camera, spawned one at the {}.",
		             pose.FromPlayerStart ? "PlayerStart" : "editor camera");
		return camera;
	}

	bool GameViewBinding::Update(TrackedRegistry& reg, const entt::entity viewport, const bool wantGameView)
	{
		const entt::entity camera = wantGameView ? FindScenePrimaryCamera(reg) : entt::entity{entt::null};

		if (camera != m_Game.Camera)
		{
			Release(reg);
			if (camera != entt::null)
			{
				Bind(reg, camera, viewport);
			}
		}

		const bool noCamera = wantGameView && camera == entt::null;
		if (noCamera && !m_WarnedNoCamera)
		{
			SS_CORE_WARN("Play: the scene has no Primary camera, so the viewport keeps the editor camera. "
			             "Mark one camera Primary.");
		}
		m_WarnedNoCamera = noCamera;
		return camera != entt::null;
	}

	GameViewBinding::CameraTarget GameViewBinding::Retarget(TrackedRegistry& reg, const CameraTarget& target)
	{
		// A default CameraTargetComponent carries a random UUID, so a camera that had none gives back zero.
		const bool hadTarget = reg.any_of<CameraTargetComponent>(target.Camera);
		reg.Ensure<CameraTargetComponent>(target.Camera);
		reg.Ensure<CameraVisibilityComponent>(target.Camera);
		auto& component = reg.Write<CameraTargetComponent>(target.Camera);
		auto& visibility = reg.Write<CameraVisibilityComponent>(target.Camera);
		const CameraTarget previous{target.Camera, hadTarget ? component.TargetViewportUUID : UUID{0},
		                            hadTarget ? component.TargetViewportEntity : entt::entity{entt::null}, visibility.Mask};

		component.TargetViewportUUID = target.ViewportUUID;
		component.TargetViewportEntity = target.Viewport;
		// Written even when unchanged: VisibilitySystem re-culls on a changed mask, not on a changed target.
		visibility.Mask = target.Mask;
		return previous;
	}

	void GameViewBinding::Restore(TrackedRegistry& reg, CameraTarget& saved)
	{
		// The game camera is gone when Stop restored the scene or another scene was opened.
		if (saved.Camera != entt::null && reg.valid(saved.Camera))
		{
			Retarget(reg, saved);
		}
		saved = {};
	}

	void GameViewBinding::Bind(TrackedRegistry& reg, const entt::entity camera, const entt::entity viewport)
	{
		for (const auto view = reg.view<const CameraTargetComponent, const DoNotSerializeComponent>();
		     const entt::entity editor : view)
		{
			if (reg.Read<CameraTargetComponent>(editor).TargetViewportEntity == viewport)
			{
				reg.Ensure<CameraVisibilityComponent>(editor);
				// A zero UUID too, or CameraRuntimeUpdateSystem resolves the old one back.
				m_Editor = Retarget(reg, {editor, UUID{0}, entt::null,
				                          reg.Read<CameraVisibilityComponent>(editor).Mask});
				break;
			}
		}

		reg.Ensure<TransformComponent>(camera);
		m_Game = Retarget(reg, {camera, reg.Read<IDComponent>(viewport).Id, viewport, Visibility::Game});
	}

	void GameViewBinding::Release(TrackedRegistry& reg)
	{
		Restore(reg, m_Game);
		Restore(reg, m_Editor);
	}
}
