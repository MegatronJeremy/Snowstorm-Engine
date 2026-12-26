#include <catch2/catch_test_macros.hpp>

#include "Snowstorm/Render/ShaderManifestReader.hpp"
#include "Snowstorm/Render/ShaderResolve.hpp"

#include <filesystem>
#include <fstream>

using namespace Snowstorm;
namespace fs = std::filesystem;

namespace
{
	struct Steps
	{
		std::string cooked, cache, dxc;
		ShaderOrigin compileOrigin = ShaderOrigin::Dxc;
		std::string calls;
		ShaderResolveStats stats;

		std::string Run()
		{
			return ResolveShaderSpirv(
			    [&]
			    { calls += "cooked "; return cooked; },
			    [&]
			    { calls += "cache "; return cache; },
			    [&](ShaderOrigin& origin)
			    { calls += "dxc"; origin = compileOrigin; return dxc; },
			    stats);
		}
	};

	fs::path FreshDir(const char* name)
	{
		const fs::path dir = fs::temp_directory_path() / name;
		fs::remove_all(dir);
		fs::create_directories(dir);
		return dir;
	}

	void Write(const fs::path& p, const std::string& bytes)
	{
		std::ofstream(p, std::ios::binary) << bytes;
	}
}

TEST_CASE("ShaderResolve: cooked store, then user cache, then dxc", "[shader]")
{
	Steps a;
	a.cooked = "c";
	a.cache = "u";
	REQUIRE(a.Run() == "c");
	REQUIRE(a.calls == "cooked ");
	REQUIRE(a.stats.cookedHits == 1);

	Steps b;
	b.cache = "u";
	REQUIRE(b.Run() == "u");
	REQUIRE(b.calls == "cooked cache ");
	REQUIRE(b.stats.cacheHits == 1);

	Steps c;
	c.dxc = "d";
	REQUIRE(c.Run() == "d");
	REQUIRE(c.calls == "cooked cache dxc");
	REQUIRE(c.stats.dxcCompiles == 1);
}

TEST_CASE("ShaderResolve: only real compiles count as dxc compiles", "[shader]")
{
	Steps raced;
	raced.dxc = "u";
	raced.compileOrigin = ShaderOrigin::UserCache;
	REQUIRE(raced.Run() == "u");
	REQUIRE(raced.stats.cacheHits == 1);
	REQUIRE(raced.stats.dxcCompiles == 0);

	Steps failed;
	REQUIRE(failed.Run().empty());
	REQUIRE(failed.stats.dxcCompiles == 0);
}

TEST_CASE("ShaderManifest: one spelling for a relative, mounted or absolute path", "[shader]")
{
	const fs::path root = fs::temp_directory_path() / "ss_engine_root";
	const fs::path file = root / "Engine" / "Shaders" / "A.frag.hlsl";
	REQUIRE(CookedSourceName(file, root, "/Engine/Shaders/A.frag.hlsl") == "Engine/Shaders/A.frag.hlsl");
	REQUIRE(CookedSourceName(file, root, file.string()) == "Engine/Shaders/A.frag.hlsl");
	REQUIRE(CookedSourceName("Engine/Shaders/A.frag.hlsl", root, "/Engine/Shaders/A.frag.hlsl") == "Engine/Shaders/A.frag.hlsl");
	REQUIRE(CookedSourceName(root.parent_path() / "game" / "B.hlsl", root, "assets/B.hlsl") == "assets/B.hlsl");
}

TEST_CASE("ShaderManifest: the cooked blob answers only while source and blob are unchanged", "[shader]")
{
	const fs::path store = FreshDir("ss_cooked_store");
	const std::string spirv = "not really spirv";

	CookedShaderEntry e;
	e.source = "Engine/Shaders/A.comp.hlsl";
	e.stage = "comp";
	e.key = 0xfedcba9876543210ull;
	e.blob = ShaderBlobName(spirv.data(), spirv.size());
	CookedShaderManifest written;
	written.dxcId = "id";
	written.entries = {e};
	Write(store / e.blob, spirv);
	Write(store / "shaders.manifest.json", CookedManifestToJson(written));

	const auto m = LoadCookedManifest(store);
	REQUIRE(m);
	REQUIRE(m->dxcId == "id");
	const auto find = [&](const std::optional<uint64_t> key)
	{ return FindCookedBlob(*m, store, e.source, "comp", {}, false, key); };

	REQUIRE(find(e.key) == store / e.blob);
	// An edited source computes another key; a shipped build has none to compute.
	REQUIRE(find(e.key + 1).empty());
	REQUIRE(find(std::nullopt) == store / e.blob);

	Write(store / e.blob, "damaged");
	REQUIRE(find(e.key).empty());
	fs::remove(store / e.blob);
	REQUIRE(find(e.key).empty());
	fs::remove_all(store);
}

TEST_CASE("ShaderManifest: an unreadable manifest is no store", "[shader]")
{
	REQUIRE_FALSE(ParseCookedManifest(""));
	REQUIRE_FALSE(ParseCookedManifest("{\"cookVersion\": 2, \"dxcId\": \"\", \"entries\": []}"));
	REQUIRE(ParseCookedManifest(CookedManifestToJson({})));
}

TEST_CASE("ShaderResolve: strict mode reports only what the cook covers", "[shader]")
{
	REQUIRE(IsCookedStoreRequest("Engine/Shaders/GI.comp.hlsl", {"SS_GI_RESTIR=1"}, false));
	REQUIRE_FALSE(IsCookedStoreRequest("Engine/Shaders/GI.comp.hlsl", {}, true));
	REQUIRE_FALSE(IsCookedStoreRequest("Engine/Shaders/GI.comp.hlsl", {"SS_WG_X=16", "SS_WG_Y=16"}, false));
	REQUIRE_FALSE(IsCookedStoreRequest("Projects/Sandbox/assets/shaders/Mandelbrot.frag.hlsl", {}, false));
}
