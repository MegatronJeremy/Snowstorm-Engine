#include <catch2/catch_test_macros.hpp>

#include "Snowstorm/Systems/MeshResolveRule.hpp"
#include "Snowstorm/Systems/ReflectionGeometrySingleton.hpp"

#include <cstddef>

using namespace Snowstorm;

TEST_CASE("MeshResolve: zero handle clears a bound instance and otherwise does nothing", "[mesh][resolve]")
{
	CHECK(DecideMeshResolve(0, true, false, false) == MeshResolveAction::Clear);
	CHECK(DecideMeshResolve(0, false, false, false) == MeshResolveAction::None);
}

TEST_CASE("MeshResolve: an unresolved handle retries and keeps whatever is bound", "[mesh][resolve]")
{
	CHECK(DecideMeshResolve(7, false, false, false) == MeshResolveAction::Retry);
	CHECK(DecideMeshResolve(7, true, false, false) == MeshResolveAction::Retry);
}

TEST_CASE("MeshResolve: a resident mesh is assigned once, then left alone", "[mesh][resolve]")
{
	CHECK(DecideMeshResolve(7, false, true, false) == MeshResolveAction::Assign);
	CHECK(DecideMeshResolve(7, true, true, false) == MeshResolveAction::Assign); // handle retargeted
	CHECK(DecideMeshResolve(7, true, true, true) == MeshResolveAction::None);
}

TEST_CASE("MeshResolve: safety net fires exactly when handle and instance disagree", "[mesh][resolve]")
{
	CHECK(MeshNeedsSafetyNetResolve(7, false));
	CHECK(MeshNeedsSafetyNetResolve(0, true));
	CHECK_FALSE(MeshNeedsSafetyNetResolve(7, true));
	CHECK_FALSE(MeshNeedsSafetyNetResolve(0, false));
}

TEST_CASE("MeshResolve: a pending load is retried every frame until it lands", "[mesh][resolve]")
{
	bool instance = false;
	for (int frame = 0; frame < 3; ++frame)
	{
		REQUIRE(MeshNeedsSafetyNetResolve(5, instance));
		REQUIRE(DecideMeshResolve(5, instance, false, false) == MeshResolveAction::Retry);
	}
	REQUIRE(DecideMeshResolve(5, instance, true, false) == MeshResolveAction::Assign);
	instance = true;
	CHECK_FALSE(MeshNeedsSafetyNetResolve(5, instance));
}

TEST_CASE("ReflectionGeometrySingleton: starts with address 0", "[reflection][tlas]")
{
	const ReflectionGeometrySingleton s;
	CHECK(s.TableAddress == 0);
}

TEST_CASE("GeometryRecord: byte offsets match the HLSL GeoRecord contract", "[reflection][tlas]")
{
	CHECK(offsetof(GeometryRecord, IndexAddress) == 8);
	CHECK(offsetof(GeometryRecord, AlbedoTextureIndex) == 16);
	CHECK(offsetof(GeometryRecord, AlphaCutoff) == 24);
	CHECK(offsetof(GeometryRecord, BaseColor) == 32);
	CHECK(offsetof(GeometryRecord, Model) == 48);
	CHECK(offsetof(GeometryRecord, MetallicRoughnessTextureIndex) == 112);
	CHECK(offsetof(GeometryRecord, Metallic) == 124);
	CHECK(offsetof(GeometryRecord, EmissiveB) == 140);
}
