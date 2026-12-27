#include <catch2/catch_test_macros.hpp>

#include "Snowstorm/Assets/MeshMetaCache.hpp"
#include "Snowstorm/Utility/Hash.hpp"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>

using namespace Snowstorm;

namespace
{
	struct TempDir
	{
		std::filesystem::path Path;

		explicit TempDir(const char* name)
		    : Path(std::filesystem::temp_directory_path() / name)
		{
			std::filesystem::remove_all(Path);
			std::filesystem::create_directories(Path);
		}

		~TempDir()
		{
			std::error_code ec;
			std::filesystem::remove_all(Path, ec);
		}
	};

	MeshBounds MakeBounds()
	{
		MeshBounds bounds;
		bounds.Box.Min = {-1.5f, 0.25f, -2.0f};
		bounds.Box.Max = {1.5f, 3.0f, 2.0f};
		bounds.Sphere.Center = {0.0f, 1.625f, 0.0f};
		bounds.Sphere.Radius = 3.5f;
		return bounds;
	}

	void WriteFile(const std::filesystem::path& path, const std::string& text)
	{
		std::ofstream out(path, std::ios::trunc | std::ios::binary);
		out << text;
	}

	std::filesystem::path MakeSource(const TempDir& dir)
	{
		const auto source = dir.Path / "crate.obj";
		WriteFile(source, "v 0 0 0\n");
		return source;
	}
}

TEST_CASE("MeshMetaCache Save then Load returns identical bounds", "[meshmetacache]")
{
	TempDir dir("ss_meshmeta_roundtrip");
	const auto source = MakeSource(dir);
	const MeshBounds in = MakeBounds();

	REQUIRE(MeshMetaCacheIO::SaveTo(dir.Path, source, 0, in));
	const auto out = MeshMetaCacheIO::LoadFrom(dir.Path, source, 0);

	REQUIRE(out.has_value());
	CHECK(out->Box.Min == in.Box.Min);
	CHECK(out->Box.Max == in.Box.Max);
	CHECK(out->Sphere.Center == in.Sphere.Center);
	CHECK(out->Sphere.Radius == in.Sphere.Radius);
}

TEST_CASE("MeshMetaCache SaveTo creates missing directories and leaves no temp file", "[meshmetacache]")
{
	TempDir dir("ss_meshmeta_mkdir");
	const auto nested = dir.Path / "a" / "b";
	const auto source = MakeSource(dir);

	REQUIRE(MeshMetaCacheIO::SaveTo(nested, source, 0, MakeBounds()));
	CHECK(std::filesystem::exists(MeshMetaCacheIO::GetCachePathIn(nested, HashFileContents(source), 0)));
	CHECK(std::distance(std::filesystem::directory_iterator(nested), std::filesystem::directory_iterator{}) == 1);
}

TEST_CASE("MeshMetaCache Load of a missing file is nullopt", "[meshmetacache]")
{
	TempDir dir("ss_meshmeta_missing");
	CHECK_FALSE(MeshMetaCacheIO::LoadFrom(dir.Path, MakeSource(dir), 0).has_value());
}

TEST_CASE("MeshMetaCache Load of a damaged file is nullopt and does not throw", "[meshmetacache]")
{
	TempDir dir("ss_meshmeta_corrupt");
	const auto source = MakeSource(dir);
	const auto path = MeshMetaCacheIO::GetCachePathIn(dir.Path, HashFileContents(source), 0);

	REQUIRE(MeshMetaCacheIO::SaveTo(dir.Path, source, 0, MakeBounds()));
	std::string good;
	{
		std::ifstream in(path, std::ios::binary);
		good.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
	}
	REQUIRE(good.size() > 20);

	SECTION("truncated mid-document")
	{
		WriteFile(path, good.substr(0, good.size() / 2));
	}
	SECTION("empty")
	{
		WriteFile(path, "");
	}
	SECTION("not json")
	{
		WriteFile(path, "this is not json");
	}
	SECTION("json but not an object")
	{
		WriteFile(path, "[1,2,3]");
	}
	SECTION("wrong version")
	{
		WriteFile(path, R"({"Version":999,"Bounds":{}})");
	}
	SECTION("version of the wrong type")
	{
		WriteFile(path, R"({"Version":"2","Bounds":{}})");
	}
	SECTION("missing Bounds")
	{
		WriteFile(path, R"({"Version":2})");
	}
	SECTION("a bounds vector with the wrong arity")
	{
		WriteFile(path, R"({"Version":2,"Bounds":{"Min":[0,0],"Max":[1,1,1],"SphereCenter":[0,0,0],"SphereRadius":1}})");
	}
	SECTION("a bounds vector element of the wrong type")
	{
		WriteFile(path, R"({"Version":2,"Bounds":{"Min":["a",0,0],"Max":[1,1,1],"SphereCenter":[0,0,0],"SphereRadius":1}})");
	}
	SECTION("a field of the wrong type")
	{
		WriteFile(path, R"({"Version":2,"Bounds":{"Min":[0,0,0],"Max":[1,1,1],"SphereCenter":[0,0,0],"SphereRadius":"big"}})");
	}

	std::optional<MeshBounds> out;
	CHECK_NOTHROW(out = MeshMetaCacheIO::LoadFrom(dir.Path, source, 0));
	CHECK_FALSE(out.has_value());
}

TEST_CASE("MeshMetaCache cache path is <dir>/<key>.json, one per submesh", "[meshmetacache]")
{
	const auto p = MeshMetaCacheIO::GetCachePathIn("cache", 0xabcULL, 0);
	CHECK(p.parent_path() == std::filesystem::path("cache"));
	CHECK(p.extension() == ".json");
	CHECK(p != MeshMetaCacheIO::GetCachePathIn("cache", 0xabcULL, 1));
}
