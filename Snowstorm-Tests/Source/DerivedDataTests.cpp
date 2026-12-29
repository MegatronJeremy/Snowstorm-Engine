#include <catch2/catch_test_macros.hpp>

#include "Snowstorm/Assets/DerivedData.hpp"
#include "Snowstorm/Assets/MeshCache.hpp"
#include "Snowstorm/Assets/MeshMetaCache.hpp"
#include "Snowstorm/Assets/SourceHashIndex.hpp"
#include "Snowstorm/Render/ShaderCache.hpp"
#include "Snowstorm/Render/ShaderResolve.hpp"
#include "Snowstorm/Render/SpirvBlobValidation.hpp"
#include "Snowstorm/Utility/EnginePaths.hpp"
#include "Snowstorm/Utility/Hash.hpp"

#include <fstream>
#include <random>
#include <string>
#include <vector>

using namespace Snowstorm;

namespace
{
	struct TempDir
	{
		std::filesystem::path Path;

		TempDir()
		{
			Path = std::filesystem::temp_directory_path() / ("ss_ddc_test_" + std::to_string(std::random_device{}()));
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
		std::ofstream(p, std::ios::binary | std::ios::trunc) << text;
	}
}

TEST_CASE("DerivedDataKey separates every input", "[ddc]")
{
	const int a = 1;
	const int b = 2;
	const auto key = DerivedDataKey(7, 1, std::as_bytes(std::span(&a, 1)));
	CHECK(key == DerivedDataKey(7, 1, std::as_bytes(std::span(&a, 1))));
	CHECK(key != DerivedDataKey(8, 1, std::as_bytes(std::span(&a, 1))));
	CHECK(key != DerivedDataKey(7, 2, std::as_bytes(std::span(&a, 1))));
	CHECK(key != DerivedDataKey(7, 1, std::as_bytes(std::span(&b, 1))));
}

TEST_CASE("Mesh blobs and bounds are named per submesh", "[ddc]")
{
	constexpr uint64_t source = 0xABCD;
	CHECK(MeshCacheIO::GetCachePath(source, -1) != MeshCacheIO::GetCachePath(source, 0));
	CHECK(MeshCacheIO::GetCachePath(source, 0) != MeshCacheIO::GetCachePath(source, 1));
	CHECK(MeshCacheIO::GetCachePath(source, 0) != MeshCacheIO::GetCachePath(source + 1, 0));
	CHECK(MeshMetaCacheIO::GetCachePath(source, 0).extension() == ".json");
}

TEST_CASE("WriteFileAtomic replaces the target and leaves no temp behind", "[ddc]")
{
	const TempDir dir;
	const auto target = dir.Path / "sub" / "entry.bin";
	CHECK(WriteFileAtomic(target, [](std::ostream& out)
	                      { return static_cast<bool>(out << "one"); }));
	CHECK(WriteFileAtomic(target, [](std::ostream& out)
	                      { return static_cast<bool>(out << "two"); }));
	CHECK_FALSE(WriteFileAtomic(target, [](std::ostream&)
	                            { return false; }));

	std::ifstream in(target);
	std::string text;
	in >> text;
	CHECK(text == "two");

	size_t files = 0;
	for ([[maybe_unused]] const auto& e : std::filesystem::directory_iterator(target.parent_path()))
	{
		++files;
	}
	CHECK(files == 1);
}

TEST_CASE("SourceHashIndex hashes content and trusts an unchanged stat", "[ddc]")
{
	const TempDir dir;
	const auto source = dir.Path / "source.txt";
	const auto indexFile = dir.Path / "index.json";
	WriteText(source, "hello");

	SourceHashIndex index(indexFile);
	const uint64_t first = index.Hash(source);
	CHECK(first != 0);
	CHECK(first == HashFileContents(source));
	CHECK(index.Hash(dir.Path / "missing.txt") == 0);

	// Same size and mtime: the index does not reread the file (git's racy-index tradeoff)
	const auto stamp = std::filesystem::last_write_time(source);
	WriteText(source, "jello");
	std::filesystem::last_write_time(source, stamp);
	CHECK(index.Hash(source) == first);

	// The entry persists, so a new process trusts the stat too
	index.Save();
	SourceHashIndex reloaded(indexFile);
	CHECK(reloaded.Hash(source) == first);

	// A size change rehashes
	WriteText(source, "hello, world");
	CHECK(index.Hash(source) == HashFileContents(source));
	CHECK(index.Hash(source) != first);
}

TEST_CASE("SourceHashIndex persists a source with a non-ASCII name", "[ddc]")
{
	const TempDir dir;
	const auto source = dir.Path / u8"za\u017Eato.txt";
	const auto indexFile = dir.Path / "index.json";
	WriteText(source, "hello");

	SourceHashIndex index(indexFile);
	const uint64_t first = index.Hash(source);
	CHECK(first != 0);
	CHECK_NOTHROW(index.Save());

	// Same size and mtime, so only a persisted entry can still answer with the old hash
	const auto stamp = std::filesystem::last_write_time(source);
	WriteText(source, "jello");
	std::filesystem::last_write_time(source, stamp);
	SourceHashIndex reloaded(indexFile);
	CHECK(reloaded.Hash(source) == first);
}

TEST_CASE("SourceHashIndex treats a damaged index file as empty", "[ddc]")
{
	const TempDir dir;
	const auto source = dir.Path / "source.txt";
	const auto indexFile = dir.Path / "index.json";
	WriteText(source, "hello");

	SECTION("not json")
	{
		WriteText(indexFile, "this is not json");
	}
	SECTION("version of the wrong type")
	{
		WriteText(indexFile, R"({"Version":"1","Entries":{}})");
	}
	SECTION("an entry with a field of the wrong type")
	{
		WriteText(indexFile, R"({"Version":1,"Entries":{"a":{"Size":"5","WriteTime":1,"Hash":1}}})");
	}

	SourceHashIndex index(indexFile);
	uint64_t hash = 0;
	CHECK_NOTHROW(hash = index.Hash(source));
	CHECK(hash == HashFileContents(source));
}

TEST_CASE("Moving the derived data root moves every artifact path", "[ddc]")
{
	const TempDir dir;
	const std::filesystem::path before = DerivedDataRoot();

	SetDerivedDataRoot(dir.Path);
	const std::filesystem::path blob = DerivedDataPath("texture", 1, ".sstex");
	const std::filesystem::path mesh = MeshCacheIO::GetCachePath(1, 0);
	SetDerivedDataRoot({});

	CHECK(blob.parent_path() == dir.Path / "texture");
	CHECK(mesh.parent_path() == dir.Path / "mesh");
	CHECK(DerivedDataRoot() == before);
}

TEST_CASE("TakeDerivedData fills a miss from another cache root", "[ddc]")
{
	const TempDir dir;
	const auto shared = dir.Path / "shared";
	std::filesystem::create_directories(shared / "texture");
	SetDerivedDataRoot(dir.Path / "out");
	const auto target = DerivedDataPath("texture", 1, ".sstex");
	const auto absent = DerivedDataPath("texture", 2, ".sstex");
	WriteText(shared / "texture" / target.filename(), "cooked");
	WriteText(shared / "texture" / "unreferenced.sstex", "other");

	CHECK_FALSE(TakeDerivedData({}, target));
	CHECK(TakeDerivedData(shared, target));
	CHECK_FALSE(TakeDerivedData(shared, absent));
	WriteText(shared / "texture" / target.filename(), "changed");
	CHECK_FALSE(TakeDerivedData(shared, target)); // an entry already there is kept
	SetDerivedDataRoot({});

	std::string text;
	std::ifstream(target) >> text;
	CHECK(text == "cooked");
	CHECK_FALSE(std::filesystem::exists(absent));
	CHECK_FALSE(std::filesystem::exists(target.parent_path() / "unreferenced.sstex"));
}

TEST_CASE("A shared cache entry answers a shader stage without dxc", "[ddc][shader]")
{
	const TempDir dir;
	const auto source = dir.Path / "Shared.frag.hlsl";
	WriteText(source, "float4 main() : SV_Target { return 0; }");

	const uint64_t headers = HashShaderHeaders(GetEngineRoot() / "Engine" / "Shaders" / "Include");
	const uint64_t key = ComputeShaderKey(ReadShaderText(source), headers, RecipeFor("frag").flagsTag, {}, false,
	                                      kShaderOptDefault);
	const std::vector<uint32_t> blob = {kSpirvMagic, 0x00010500u, 0u, 42u, 0u};
	const std::string bytes(reinterpret_cast<const char*>(blob.data()), blob.size() * sizeof(uint32_t));
	const std::string name = "Shared.frag_" + ShaderKeyToHex(key) + ".spv";
	std::filesystem::create_directories(dir.Path / "shared");
	WriteText(dir.Path / "shared" / name, bytes);
	WriteText(dir.Path / "shared" / (name + ".key"), SerializeBlobStamp(MakeBlobStamp(key, bytes.data(), bytes.size())));

	const uint32_t compiles = g_ShaderResolveStats.dxcCompiles.load();
	std::string spv;
	REQUIRE(CompileStageFileToSpirvCache(dir.Path / "out", source.string(), "frag", {}, false, kShaderOptDefault, spv,
	                                     dir.Path / "shared"));
	CHECK(std::filesystem::path(spv) == dir.Path / "out" / name);
	CHECK(std::filesystem::file_size(spv) == bytes.size());
	CHECK(std::filesystem::exists(spv + ".key"));
	CHECK(g_ShaderResolveStats.dxcCompiles.load() == compiles);
}
