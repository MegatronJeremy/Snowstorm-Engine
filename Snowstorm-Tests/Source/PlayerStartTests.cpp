#include <catch2/catch_test_macros.hpp>

#include "Snowstorm/Components/ComponentRegistry.hpp"
#include "Snowstorm/Components/PlayerStartComponent.hpp"
#include "Snowstorm/Components/TransformComponent.hpp"
#include "Snowstorm/World/Entity.hpp"
#include "Snowstorm/World/SceneSerializer.hpp"
#include "Snowstorm/World/SpawnPose.hpp"
#include "Snowstorm/World/World.hpp"

#include <nlohmann/json.hpp>

using namespace Snowstorm;

namespace
{
	const TransformComponent k_EditorPose{.Position = {1.0f, 2.0f, 3.0f}, .Rotation = {0.1f, 0.2f, 0.0f}};

	Entity AddStart(World& world, const uint64_t id, const glm::vec3& position, const bool enabled = true)
	{
		Entity e = world.CreateEntityWithUUID(Snowstorm::UUID{id}, "Start");
		e.AddComponent<TransformComponent>(TransformComponent{.Position = position, .Rotation = {0.0f, 1.5f, 0.0f}});
		e.AddComponent<PlayerStartComponent>().Enabled = enabled;
		return e;
	}
}

TEST_CASE("Spawn pose falls back to the editor camera without an enabled PlayerStart", "[play][playerstart]")
{
	World world;
	AddStart(world, 1, {9.0f, 9.0f, 9.0f}, false);
	world.CreateEntityWithUUID(Snowstorm::UUID{2}, "NoTransform").AddComponent<PlayerStartComponent>();

	const SpawnPose pose = SelectSpawnPose(world.GetRegistry(), k_EditorPose);
	CHECK_FALSE(pose.FromPlayerStart);
	CHECK(pose.Position == k_EditorPose.Position);
	CHECK(pose.Rotation == k_EditorPose.Rotation);
}

TEST_CASE("Spawn pose comes from the PlayerStart", "[play][playerstart]")
{
	World world;
	AddStart(world, 1, {4.0f, 5.0f, 6.0f});

	const SpawnPose pose = SelectSpawnPose(world.GetRegistry(), k_EditorPose);
	CHECK(pose.FromPlayerStart);
	CHECK(pose.Position == glm::vec3{4.0f, 5.0f, 6.0f});
	CHECK(pose.Rotation == glm::vec3{0.0f, 1.5f, 0.0f});
}

TEST_CASE("The lowest UUID wins among several PlayerStarts in any creation order", "[play][playerstart]")
{
	for (const bool lowestFirst : {true, false})
	{
		World world;
		AddStart(world, lowestFirst ? 3 : 7, {lowestFirst ? 3.0f : 7.0f, 0.0f, 0.0f});
		AddStart(world, lowestFirst ? 7 : 3, {lowestFirst ? 7.0f : 3.0f, 0.0f, 0.0f});
		AddStart(world, 1, {1.0f, 0.0f, 0.0f}, false);

		CHECK(SelectSpawnPose(world.GetRegistry(), k_EditorPose).Position.x == 3.0f);
	}
}

TEST_CASE("PlayerStartComponent round-trips and an empty block loads enabled", "[serialize][playerstart]")
{
	World world;
	AddStart(world, 1, {4.0f, 5.0f, 6.0f}, false);
	AddStart(world, 2, {7.0f, 8.0f, 9.0f});

	World loaded;
	REQUIRE(SceneSerializer::DeserializeFromString(loaded, SceneSerializer::SerializeToString(world)));
	const Entity off = loaded.FindEntityByUUID(Snowstorm::UUID{1});
	REQUIRE(off);
	REQUIRE(off.HasComponent<PlayerStartComponent>());
	CHECK_FALSE(off.GetComponent<PlayerStartComponent>().Enabled);
	CHECK(SelectSpawnPose(loaded.GetRegistry(), k_EditorPose).Position == glm::vec3{7.0f, 8.0f, 9.0f});

	const Entity empty = SceneSerializer::DeserializeEntity(
	    world, nlohmann::json::parse(R"({"UUID":"42","Name":"E","Components":{"Snowstorm::PlayerStartComponent":{}}})"));
	REQUIRE(empty);
	REQUIRE(empty.HasComponent<PlayerStartComponent>());
	CHECK(empty.GetComponent<PlayerStartComponent>().Enabled);
}
