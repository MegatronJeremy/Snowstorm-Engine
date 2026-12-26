#include <catch2/catch_test_macros.hpp>

#include "Snowstorm/Components/ComponentRegistry.hpp"
#include "Snowstorm/Components/Light2DComponent.hpp"
#include "Snowstorm/World/Entity.hpp"
#include "Snowstorm/World/SceneSerializer.hpp"
#include "Snowstorm/World/World.hpp"

#include <nlohmann/json.hpp>

using namespace Snowstorm;

TEST_CASE("Light2DComponent round-trips every reflected property", "[serialize][light2d]")
{
	World world;
	Entity e = world.CreateEntityWithUUID(Snowstorm::UUID{1}, "Light");
	auto& l = e.AddComponent<Light2DComponent>();
	l.Type = Light2DType::Global;
	l.Color = {0.25f, 0.5f, 0.75f};
	l.Intensity = 2.5f;
	l.Radius = 12.5f;
	l.Falloff = 3.0f;

	World loaded;
	REQUIRE(SceneSerializer::DeserializeFromString(loaded, SceneSerializer::SerializeToString(world)));
	const Entity r = loaded.FindEntityByUUID(Snowstorm::UUID{1});
	REQUIRE(r);
	REQUIRE(r.HasComponent<Light2DComponent>());
	const auto& g = r.GetComponent<Light2DComponent>();
	CHECK(g.Type == Light2DType::Global);
	CHECK(g.Color == glm::vec3{0.25f, 0.5f, 0.75f});
	CHECK(g.Intensity == 2.5f);
	CHECK(g.Radius == 12.5f);
	CHECK(g.Falloff == 3.0f);
}

TEST_CASE("Missing 2D light keys load the component defaults", "[serialize][light2d]")
{
	World world;
	const Entity e = SceneSerializer::DeserializeEntity(
	    world, nlohmann::json::parse(R"({"UUID":"42","Name":"E","Components":{"Snowstorm::Light2DComponent":{}}})"));
	REQUIRE(e);
	REQUIRE(e.HasComponent<Light2DComponent>());

	const Light2DComponent d;
	const auto& g = e.GetComponent<Light2DComponent>();
	CHECK(g.Type == d.Type);
	CHECK(g.Color == d.Color);
	CHECK(g.Intensity == d.Intensity);
	CHECK(g.Radius == d.Radius);
	CHECK(g.Falloff == d.Falloff);
}

TEST_CASE("A dimension suffix stays with its number in component headers", "[light2d]")
{
	CHECK(PrettyComponentName("Snowstorm::Light2DComponent") == "LIGHT2D");
	CHECK(PrettyComponentName("Snowstorm::Box2Collider") == "BOX2 COLLIDER");
}
