#include <catch2/catch_test_macros.hpp>

#include "Snowstorm/Components/CameraComponent.hpp"
#include "Snowstorm/Components/CameraTargetComponent.hpp"
#include "Snowstorm/Components/DoNotSerializeComponent.hpp"
#include "Snowstorm/Components/IDComponent.hpp"
#include "Snowstorm/Components/PlayerStartComponent.hpp"
#include "Snowstorm/Components/TransformComponent.hpp"
#include "Snowstorm/Components/VisibilityComponents.hpp"
#include "Snowstorm/Render/GameViewCamera.hpp"
#include "Snowstorm/Render/SceneBounds.hpp"
#include "Snowstorm/Systems/PrimaryCameraSystem.hpp"
#include "Snowstorm/World/Entity.hpp"
#include "Snowstorm/World/World.hpp"

using namespace Snowstorm;

namespace
{
	Entity AddEditorCamera(World& world, const Entity viewport)
	{
		Entity editor = world.CreateEntity("Editor Camera");
		editor.AddComponent<DoNotSerializeComponent>();
		editor.AddComponent<CameraComponent>().Primary = false;
		auto& target = editor.AddComponent<CameraTargetComponent>();
		target.TargetViewportUUID = viewport.GetComponent<IDComponent>().Id;
		target.TargetViewportEntity = viewport.Handle();
		editor.AddComponent<CameraVisibilityComponent>().Mask = Visibility::Scene;
		return editor;
	}

	Entity AddCamera(World& world, const char* name, const bool primary)
	{
		Entity camera = world.CreateEntity(name);
		camera.AddComponent<CameraComponent>().Primary = primary;
		return camera;
	}

	void SetPrimary(World& world, const Entity camera, const bool primary)
	{
		world.GetRegistry().patch<CameraComponent>(camera.Handle(), [primary](CameraComponent& c)
		                                           { c.Primary = primary; });
	}
}

TEST_CASE("GameViewBinding lends the viewport to the Primary camera and takes it back", "[gameview]")
{
	World world;
	auto& reg = world.GetRegistry();
	const Entity viewport = world.CreateEntity("Viewport");
	const Entity editor = AddEditorCamera(world, viewport);
	const Entity game = AddCamera(world, "Game", true);
	GameViewBinding binding;

	binding.Update(reg, viewport.Handle(), false);
	CHECK(ResolveViewportCamera(reg, viewport.Handle()) == editor.Handle());
	CHECK_FALSE(reg.any_of<CameraTargetComponent>(game.Handle()));

	CHECK(binding.Update(reg, viewport.Handle(), true));
	CHECK(ResolveViewportCamera(reg, viewport.Handle()) == game.Handle());
	CHECK(reg.Read<CameraTargetComponent>(game.Handle()).TargetViewportUUID ==
	      reg.Read<IDComponent>(viewport.Handle()).Id);
	CHECK(reg.Read<CameraVisibilityComponent>(game.Handle()).Mask == Visibility::Game);
	CHECK(reg.all_of<TransformComponent>(game.Handle()));

	CHECK_FALSE(binding.Update(reg, viewport.Handle(), false));
	CHECK(ResolveViewportCamera(reg, viewport.Handle()) == editor.Handle());
	CHECK(reg.Read<CameraTargetComponent>(game.Handle()).TargetViewportUUID.Value() == 0);
	CHECK(reg.Read<CameraTargetComponent>(editor.Handle()).TargetViewportUUID ==
	      reg.Read<IDComponent>(viewport.Handle()).Id);
	CHECK(reg.Read<CameraVisibilityComponent>(editor.Handle()).Mask == Visibility::Scene);
}

TEST_CASE("GameViewBinding keeps the editor camera without a Primary camera", "[gameview]")
{
	World world;
	auto& reg = world.GetRegistry();
	const Entity viewport = world.CreateEntity("Viewport");
	const Entity editor = AddEditorCamera(world, viewport);
	AddCamera(world, "Secondary", false);
	GameViewBinding binding;

	CHECK_FALSE(binding.Update(reg, viewport.Handle(), true));
	CHECK(ResolveViewportCamera(reg, viewport.Handle()) == editor.Handle());

	const Entity game = AddCamera(world, "Game", true);
	CHECK(binding.Update(reg, viewport.Handle(), true));
	CHECK(ResolveViewportCamera(reg, viewport.Handle()) == game.Handle());

	SetPrimary(world, game, false);
	CHECK_FALSE(binding.Update(reg, viewport.Handle(), true));
	CHECK(ResolveViewportCamera(reg, viewport.Handle()) == editor.Handle());
}

TEST_CASE("GameViewBinding cuts to a newly Primary camera without showing the editor camera", "[gameview]")
{
	World world;
	auto& reg = world.GetRegistry();
	const Entity viewport = world.CreateEntity("Viewport");
	const Entity editor = AddEditorCamera(world, viewport);
	const Entity a = AddCamera(world, "A", true);
	const Entity b = AddCamera(world, "B", false);
	PrimaryCameraSystem primary(&world);
	GameViewBinding binding;
	binding.Update(reg, viewport.Handle(), true);
	reg.ClearTrackedComponents();

	// A script marks B Primary and leaves A for PrimaryCameraSystem to demote.
	SetPrimary(world, b, true);
	binding.Update(reg, viewport.Handle(), true);
	CHECK(ResolveViewportCamera(reg, viewport.Handle()) != editor.Handle());
	primary.Execute(Timestep{0.016f});
	CHECK(ResolveViewportCamera(reg, viewport.Handle()) != editor.Handle());
	binding.Update(reg, viewport.Handle(), true);
	CHECK(ResolveViewportCamera(reg, viewport.Handle()) == b.Handle());

	// A script swaps the flags itself, during Logic.
	SetPrimary(world, b, false);
	SetPrimary(world, a, true);
	CHECK(ResolveViewportCamera(reg, viewport.Handle()) == b.Handle());
	binding.Update(reg, viewport.Handle(), true);
	CHECK(ResolveViewportCamera(reg, viewport.Handle()) == a.Handle());
}

TEST_CASE("GameViewBinding survives its camera being destroyed", "[gameview]")
{
	World world;
	auto& reg = world.GetRegistry();
	const Entity viewport = world.CreateEntity("Viewport");
	const Entity editor = AddEditorCamera(world, viewport);
	const Entity game = AddCamera(world, "Game", true);
	GameViewBinding binding;
	binding.Update(reg, viewport.Handle(), true);

	world.ClearSceneEntities();
	CHECK_FALSE(reg.valid(game.Handle()));
	CHECK_FALSE(binding.Update(reg, viewport.Handle(), false));
	CHECK(ResolveViewportCamera(reg, viewport.Handle()) == editor.Handle());
}

TEST_CASE("Possessed play without a Primary camera spawns one at the PlayerStart", "[gameview]")
{
	World world;
	auto& reg = world.GetRegistry();
	const Entity viewport = world.CreateEntity("Viewport");
	const Entity editor = AddEditorCamera(world, viewport);
	reg.Ensure<TransformComponent>(editor.Handle());
	reg.Write<TransformComponent>(editor.Handle()).Position = {0.0f, 0.0f, 15.0f};
	reg.Write<CameraComponent>(editor.Handle()).PerspectiveFar = 1000.0f;
	Entity start = world.CreateEntity("Start");
	start.AddComponent<PlayerStartComponent>();
	start.AddComponent<TransformComponent>();
	start.WriteComponent<TransformComponent>().Position = {1.0f, 2.0f, 3.0f};

	const entt::entity camera = SpawnPlayCameraIfNone(world, editor.Handle());
	REQUIRE(reg.valid(camera));
	CHECK(FindScenePrimaryCamera(reg) == camera);
	CHECK(reg.Read<TransformComponent>(camera).Position == glm::vec3{1.0f, 2.0f, 3.0f});
	CHECK(reg.Read<CameraComponent>(camera).PerspectiveFar == 1000.0f);
	CHECK(SpawnPlayCameraIfNone(world, editor.Handle()) == entt::entity{entt::null});

	GameViewBinding binding;
	CHECK(binding.Update(reg, viewport.Handle(), true));
	CHECK(ResolveViewportCamera(reg, viewport.Handle()) == camera);

	// Stop's restore clears the scene, which takes the spawned camera and keeps the editor's.
	world.ClearSceneEntities();
	CHECK_FALSE(reg.valid(camera));
	CHECK(reg.valid(editor.Handle()));
}

TEST_CASE("The spawned play camera falls back to the editor camera pose", "[gameview]")
{
	World world;
	auto& reg = world.GetRegistry();
	const Entity viewport = world.CreateEntity("Viewport");
	const Entity editor = AddEditorCamera(world, viewport);
	reg.Ensure<TransformComponent>(editor.Handle());
	reg.Write<TransformComponent>(editor.Handle()).Position = {0.0f, 0.0f, 15.0f};

	const entt::entity camera = SpawnPlayCameraIfNone(world, editor.Handle());
	REQUIRE(reg.valid(camera));
	CHECK(reg.Read<TransformComponent>(camera).Position == glm::vec3{0.0f, 0.0f, 15.0f});
}

TEST_CASE("Possessed play spawns no camera when the scene has a Primary one", "[gameview]")
{
	World world;
	const Entity game = AddCamera(world, "Game", true);

	CHECK(SpawnPlayCameraIfNone(world, entt::null) == entt::entity{entt::null});
	CHECK(FindScenePrimaryCamera(world.GetRegistry()) == game.Handle());
}
