#include <catch2/catch_test_macros.hpp>

#include "Snowstorm/Components/CameraComponent.hpp"
#include "Snowstorm/Components/CameraTargetComponent.hpp"
#include "Snowstorm/Components/DoNotSerializeComponent.hpp"
#include "Snowstorm/Components/IDComponent.hpp"
#include "Snowstorm/Components/TransformComponent.hpp"
#include "Snowstorm/Components/VisibilityComponents.hpp"
#include "Snowstorm/Render/GameViewCamera.hpp"
#include "Snowstorm/Render/SceneBounds.hpp"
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
		editor.AddComponent<CameraTargetComponent>().TargetViewportEntity = viewport.Handle();
		return editor;
	}

	Entity AddCamera(World& world, const char* name, const bool primary)
	{
		Entity camera = world.CreateEntity(name);
		camera.AddComponent<CameraComponent>().Primary = primary;
		return camera;
	}
}

TEST_CASE("SelectGameViewCamera takes the one authored Primary camera", "[gameview]")
{
	World world;
	const auto& reg = world.GetRegistry();
	CHECK(SelectGameViewCamera(reg).Problem == GameViewProblem::NoPrimaryCamera);

	Entity editor = world.CreateEntity("Editor Camera");
	editor.AddComponent<DoNotSerializeComponent>();
	editor.AddComponent<CameraComponent>().Primary = true;
	AddCamera(world, "Secondary", false);
	CHECK(SelectGameViewCamera(reg).Problem == GameViewProblem::NoPrimaryCamera);
	CHECK((SelectGameViewCamera(reg).Camera == entt::null));

	const Entity game = AddCamera(world, "Game", true);
	CHECK(SelectGameViewCamera(reg).Problem == GameViewProblem::None);
	CHECK(SelectGameViewCamera(reg).Camera == game.Handle());

	AddCamera(world, "Second Game", true);
	CHECK(SelectGameViewCamera(reg).Problem == GameViewProblem::SeveralPrimaryCameras);
	CHECK((SelectGameViewCamera(reg).Camera == entt::null));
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

	CHECK(binding.Update(reg, viewport.Handle(), true) == GameViewProblem::None);
	CHECK(ResolveViewportCamera(reg, viewport.Handle()) == game.Handle());
	CHECK(reg.Read<CameraTargetComponent>(game.Handle()).TargetViewportUUID ==
	      reg.Read<IDComponent>(viewport.Handle()).Id);
	CHECK(reg.Read<CameraVisibilityComponent>(game.Handle()).Mask == Visibility::Game);
	CHECK(reg.all_of<TransformComponent>(game.Handle()));

	binding.Update(reg, viewport.Handle(), false);
	CHECK(ResolveViewportCamera(reg, viewport.Handle()) == editor.Handle());
	CHECK(reg.Read<CameraTargetComponent>(game.Handle()).TargetViewportUUID.Value() == 0);
}

TEST_CASE("GameViewBinding keeps the editor camera without exactly one Primary camera", "[gameview]")
{
	World world;
	auto& reg = world.GetRegistry();
	const Entity viewport = world.CreateEntity("Viewport");
	const Entity editor = AddEditorCamera(world, viewport);
	GameViewBinding binding;

	CHECK(binding.Update(reg, viewport.Handle(), true) == GameViewProblem::NoPrimaryCamera);
	CHECK(ResolveViewportCamera(reg, viewport.Handle()) == editor.Handle());

	const Entity first = AddCamera(world, "First", true);
	binding.Update(reg, viewport.Handle(), true);
	CHECK(ResolveViewportCamera(reg, viewport.Handle()) == first.Handle());

	AddCamera(world, "Second", true);
	CHECK(binding.Update(reg, viewport.Handle(), true) == GameViewProblem::SeveralPrimaryCameras);
	CHECK(ResolveViewportCamera(reg, viewport.Handle()) == editor.Handle());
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
	binding.Update(reg, viewport.Handle(), false);
	CHECK(reg.valid(editor.Handle()));
}
