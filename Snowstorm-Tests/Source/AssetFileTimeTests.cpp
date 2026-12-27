#include <catch2/catch_test_macros.hpp>

#include "Snowstorm/Assets/AssetFileTime.hpp"
#include "Snowstorm/Utility/Hash.hpp"

#include <atomic>
#include <chrono>
#include <fstream>
#include <string>

using namespace Snowstorm;
namespace fs = std::filesystem;

namespace
{
	struct TempDir
	{
		fs::path Root;

		TempDir()
		{
			static std::atomic<int> counter{0};
			Root = fs::temp_directory_path() / ("ss_filetime_" + std::to_string(counter++) + "_" + std::to_string(reinterpret_cast<uintptr_t>(this)));
			fs::remove_all(Root);
			fs::create_directories(Root);
		}

		~TempDir()
		{
			std::error_code ec;
			fs::remove_all(Root, ec);
		}
	};

	void WriteText(const fs::path& path, const std::string& text)
	{
		std::ofstream(path, std::ios::binary) << text;
	}

	// Sets the stamp explicitly so no test depends on the filesystem's timestamp granularity.
	void SetWriteTime(const fs::path& path, std::chrono::hours offset)
	{
		fs::last_write_time(path, fs::file_time_type::clock::now() + offset);
	}
}

TEST_CASE("GetFileWriteTimeU64: missing file reads 0", "[assets][filetime]")
{
	TempDir dir;
	CHECK(GetFileWriteTimeU64(dir.Root / "absent.bin") == 0);
}

TEST_CASE("GetFileWriteTimeU64: stable across reads, changes after the stamp moves", "[assets][filetime]")
{
	TempDir dir;
	const auto file = dir.Root / "a.bin";
	WriteText(file, "one");
	SetWriteTime(file, std::chrono::hours(-2));

	const uint64_t first = GetFileWriteTimeU64(file);
	CHECK(first != 0);
	CHECK(GetFileWriteTimeU64(file) == first);

	SetWriteTime(file, std::chrono::hours(-1));
	const uint64_t later = GetFileWriteTimeU64(file);
	CHECK(later != first);
	CHECK(later > first);
}
