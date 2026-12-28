#include <catch2/catch_test_macros.hpp>

#include "Snowstorm/Assets/MeshCache.hpp"
#include "Snowstorm/Assets/MeshMetaCache.hpp"
#include "Snowstorm/Assets/MeshSourceHash.hpp"
#include "Snowstorm/Utility/Hash.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>

using namespace Snowstorm;

namespace
{
	struct TempDir
	{
		std::filesystem::path Path;

		TempDir()
		    : Path(std::filesystem::temp_directory_path() / ("ss_meshhash_test_" + std::to_string(std::random_device{}())))
		{
			std::filesystem::create_directories(Path);
		}
		~TempDir()
		{
			std::error_code ec;
			std::filesystem::remove_all(Path, ec);
		}
	};

	void WriteText(const std::filesystem::path& p, const std::string& text)
	{
		std::filesystem::create_directories(p.parent_path());
		std::ofstream(p, std::ios::binary | std::ios::trunc) << text;
	}

	// Rewrites the file and moves its mtime, so the stamp-trusting hash index rereads it.
	void Edit(const std::filesystem::path& p, const std::string& text)
	{
		const auto stamp = std::filesystem::last_write_time(p);
		WriteText(p, text);
		std::filesystem::last_write_time(p, stamp + std::chrono::hours(1));
	}

	std::string Gltf(const std::string& uri)
	{
		return R"({"asset":{"version":"2.0"},"buffers":[{"byteLength":4,"uri":")" + uri + R"("}]})";
	}

	CookedMesh Triangle()
	{
		CookedMesh mesh;
		mesh.Vertices.resize(3);
		mesh.Indices = {0, 1, 2};
		return mesh;
	}
}

TEST_CASE("A change to a .gltf's external buffer alone misses the mesh and bounds caches", "[ddc]")
{
	const TempDir dir;
	const auto gltf = dir.Path / "m.gltf";
	const auto bin = dir.Path / "m.bin";
	const auto cache = dir.Path / "cache";
	WriteText(gltf, Gltf("m.bin"));
	WriteText(bin, "aaaa");

	const uint64_t before = MeshSourceHash(gltf);
	CHECK(before != 0);
	REQUIRE(MeshCacheIO::SaveTo(cache, gltf, 0, Triangle()));
	REQUIRE(MeshMetaCacheIO::SaveTo(cache, gltf, 0, MeshBounds{}));
	REQUIRE(MeshCacheIO::LoadFrom(cache, gltf, 0).has_value());
	REQUIRE(MeshMetaCacheIO::LoadFrom(cache, gltf, 0).has_value());

	Edit(bin, "bbbb");

	CHECK(MeshSourceHash(gltf) != before);
	CHECK_FALSE(MeshCacheIO::LoadFrom(cache, gltf, 0).has_value());
	CHECK_FALSE(MeshMetaCacheIO::LoadFrom(cache, gltf, 0).has_value());
}

TEST_CASE("Identical .gltf text over different buffers gives different mesh hashes", "[ddc]")
{
	const TempDir dir;
	const auto a = dir.Path / "a" / "m.gltf";
	const auto b = dir.Path / "b" / "m.gltf";
	WriteText(a, Gltf("m.bin"));
	WriteText(b, Gltf("m.bin"));
	WriteText(a.parent_path() / "m.bin", "aaaa");
	WriteText(b.parent_path() / "m.bin", "bbbb");

	CHECK(MeshSourceHash(a) != MeshSourceHash(b));
}

TEST_CASE("A .gltf buffer uri resolves relative to the .gltf, literal or percent-encoded", "[ddc]")
{
	const TempDir dir;
	const auto gltf = dir.Path / "m.gltf";

	SECTION("in a subfolder")
	{
		WriteText(dir.Path / "data" / "m.bin", "aaaa");
		WriteText(gltf, Gltf("data/m.bin"));
		CHECK(MeshSourceHash(gltf) != 0);
	}
	SECTION("percent-encoded")
	{
		WriteText(dir.Path / "my mesh.bin", "aaaa");
		WriteText(gltf, Gltf("my%20mesh.bin"));
		CHECK(MeshSourceHash(gltf) != 0);
	}
	SECTION("a file named with the percent sign")
	{
		WriteText(dir.Path / "my%20mesh.bin", "aaaa");
		WriteText(gltf, Gltf("my%20mesh.bin"));
		CHECK(MeshSourceHash(gltf) != 0);
	}
}

TEST_CASE("A missing buffer or a damaged .gltf is a cache miss", "[ddc]")
{
	const TempDir dir;
	const auto gltf = dir.Path / "m.gltf";

	SECTION("missing buffer")
	{
		WriteText(gltf, Gltf("gone.bin"));
	}
	SECTION("missing buffer whose escapes are not UTF-8")
	{
		WriteText(gltf, Gltf("caf%E9.bin"));
	}
	SECTION("not json")
	{
		WriteText(gltf, "this is not json");
	}

	CHECK(MeshSourceHash(gltf) == 0);
	CHECK_FALSE(MeshCacheIO::SaveTo(dir.Path / "cache", gltf, 0, Triangle()));
}

TEST_CASE("Sources without external buffers hash as the file alone", "[ddc]")
{
	const TempDir dir;
	const auto obj = dir.Path / "m.obj";
	const auto embedded = dir.Path / "embedded.gltf";
	WriteText(obj, "v 0 0 0\n");
	WriteText(embedded, Gltf("data:application/octet-stream;base64,AAAAAA=="));

	CHECK(MeshSourceHash(obj) == HashFileContents(obj));
	CHECK(MeshSourceHash(embedded) == HashFileContents(embedded));
}
