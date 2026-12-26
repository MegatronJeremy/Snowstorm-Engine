#include <catch2/catch_test_macros.hpp>

#include "Snowstorm/Assets/IBLCache.hpp"

#include <filesystem>
#include <vector>

using namespace Snowstorm;

namespace
{
	EnvironmentDataBlock MakeEnv()
	{
		EnvironmentDataBlock e{};
		e.SkyZenithColor = {0.1f, 0.2f, 0.45f};
		e.SkyHorizonColor = {0.5f, 0.6f, 0.75f};
		e.GroundColor = {0.12f, 0.11f, 0.10f};
		e.SkyIntensity = 0.3f;
		e.DrawProceduralSky = true;
		return e;
	}

	LightDataBlock MakeLights()
	{
		LightDataBlock l{};
		l.LightCount = 1;
		l.Lights[0].Direction = {1.2f, -1.4f, -0.7f};
		l.Lights[0].Color = {1.0f, 0.97f, 0.9f};
		l.Lights[0].Intensity = 1.0f;
		return l;
	}
}

// Same inputs -> same hash (the cache key must be reproducible across runs), and each bake-relevant field
// must change it (else two visually-different environments would collide onto one cache file -> wrong maps).
TEST_CASE("IBL environment hash is stable and field-sensitive", "[ibl][cache]")
{
	const EnvironmentDataBlock env = MakeEnv();
	const LightDataBlock lights = MakeLights();
	const uint64_t base = HashIBLEnvironment(env, lights);

	// Reproducible.
	CHECK(HashIBLEnvironment(env, lights) == base);
	CHECK(HashIBLEnvironment(MakeEnv(), MakeLights()) == base);

	// Each environment field the bake reads perturbs the hash.
	{
		EnvironmentDataBlock e = env;
		e.SkyZenithColor.x += 0.01f;
		CHECK(HashIBLEnvironment(e, lights) != base);
	}
	{
		EnvironmentDataBlock e = env;
		e.SkyHorizonColor.y += 0.01f;
		CHECK(HashIBLEnvironment(e, lights) != base);
	}
	{
		EnvironmentDataBlock e = env;
		e.GroundColor.z += 0.01f;
		CHECK(HashIBLEnvironment(e, lights) != base);
	}
	{
		EnvironmentDataBlock e = env;
		e.SkyIntensity += 0.01f;
		CHECK(HashIBLEnvironment(e, lights) != base);
	}

	// The sun (direction / color / intensity) is baked into the captured sky, so it's part of the key too.
	{
		LightDataBlock l = lights;
		l.Lights[0].Direction.x += 0.01f;
		CHECK(HashIBLEnvironment(env, l) != base);
	}
	{
		LightDataBlock l = lights;
		l.Lights[0].Intensity += 0.01f;
		CHECK(HashIBLEnvironment(env, l) != base);
	}

	// No-sun keys differently from a present (even zeroed) sun.
	{
		LightDataBlock l = lights;
		l.LightCount = 0;
		CHECK(HashIBLEnvironment(env, l) != base);
	}
}

// Save then Load must reproduce the maps byte-for-byte (the whole point: a hit re-uploads identical texels).
// Load also enforces the dimension guard and the env-hash match.
TEST_CASE("IBL cache round-trips the cooked maps", "[ibl][cache]")
{
	constexpr uint32_t kIrr = 4; // tiny stand-in dims (real bake uses 32/128/256 — irrelevant to the I/O)
	constexpr uint32_t kPref = 4;
	constexpr uint32_t kPrefMips = 3;
	constexpr uint32_t kLut = 4;
	constexpr uint64_t kHash = 0xABCDEF0123456789ull;

	CookedIBL src;
	src.IrradianceSize = kIrr;
	src.PrefilteredSize = kPref;
	src.PrefilteredMips = kPrefMips;
	src.BRDFLutSize = kLut;

	// Fill with a deterministic byte pattern so a mis-ordered face/mip is caught.
	src.Irradiance.assign(6, std::vector<std::vector<uint8_t>>(1));
	for (uint32_t f = 0; f < 6; ++f)
	{
		src.Irradiance[f][0] = {static_cast<uint8_t>(f + 1), static_cast<uint8_t>(0xA0 + f)};
	}
	src.Prefiltered.assign(6, std::vector<std::vector<uint8_t>>(kPrefMips));
	for (uint32_t f = 0; f < 6; ++f)
	{
		for (uint32_t m = 0; m < kPrefMips; ++m)
		{
			src.Prefiltered[f][m] = {static_cast<uint8_t>(f), static_cast<uint8_t>(m), 0x5Cu};
		}
	}
	src.BRDFLut = {0xDE, 0xAD, 0xBE, 0xEF};

	REQUIRE(IBLCacheIO::Save(kHash, src));

	const std::optional<CookedIBL> loaded = IBLCacheIO::Load(kHash, kIrr, kPref, kPrefMips, kLut);
	REQUIRE(loaded.has_value());

	CHECK(loaded->IrradianceSize == kIrr);
	CHECK(loaded->PrefilteredSize == kPref);
	CHECK(loaded->PrefilteredMips == kPrefMips);
	CHECK(loaded->BRDFLutSize == kLut);
	CHECK(loaded->Irradiance == src.Irradiance);
	CHECK(loaded->Prefiltered == src.Prefiltered);
	CHECK(loaded->BRDFLut == src.BRDFLut);

	// Wrong env hash -> miss.
	CHECK_FALSE(IBLCacheIO::Load(kHash ^ 0x1, kIrr, kPref, kPrefMips, kLut).has_value());
	// Dimension mismatch -> miss (guards against a stale file from a different bake config).
	CHECK_FALSE(IBLCacheIO::Load(kHash, kIrr + 1, kPref, kPrefMips, kLut).has_value());
	CHECK_FALSE(std::filesystem::exists(IBLCacheIO::GetCachePath(kHash)));

	std::error_code ec;
	std::filesystem::remove(IBLCacheIO::GetCachePath(kHash), ec);
}

// An all-zero readback cached under an unchanged key is loaded by every later run, so Save refuses it.
TEST_CASE("IBL cache refuses an all-zero payload", "[ibl][cache]")
{
	constexpr uint32_t kSize = 2;
	constexpr uint32_t kMips = 2;
	constexpr uint64_t kHash = 0x0123456789ABCDEFull;
	std::error_code ec;
	std::filesystem::remove(IBLCacheIO::GetCachePath(kHash), ec);

	CookedIBL ibl;
	ibl.IrradianceSize = kSize;
	ibl.PrefilteredSize = kSize;
	ibl.PrefilteredMips = kMips;
	ibl.BRDFLutSize = kSize;
	ibl.Irradiance.assign(6, std::vector<std::vector<uint8_t>>(1, std::vector<uint8_t>(4, 0)));
	ibl.Prefiltered.assign(6, std::vector<std::vector<uint8_t>>(kMips, std::vector<uint8_t>(4, 0)));
	ibl.BRDFLut.assign(4, 0);

	CHECK(IsAllZero(ibl));
	CHECK_FALSE(IBLCacheIO::Save(kHash, ibl));
	CHECK_FALSE(std::filesystem::exists(IBLCacheIO::GetCachePath(kHash)));

	ibl.Prefiltered[5][kMips - 1][3] = 1;
	CHECK_FALSE(IsAllZero(ibl));
	REQUIRE(IBLCacheIO::Save(kHash, ibl));
	CHECK(IBLCacheIO::Load(kHash, kSize, kSize, kMips, kSize).has_value());
	std::filesystem::remove(IBLCacheIO::GetCachePath(kHash), ec);
}

TEST_CASE("IBL cache deletes a truncated blob", "[ibl][cache]")
{
	constexpr uint32_t kSize = 2;
	constexpr uint32_t kMips = 2;
	constexpr uint64_t kHash = 0xFEDCBA9876543210ull;

	CookedIBL ibl;
	ibl.IrradianceSize = kSize;
	ibl.PrefilteredSize = kSize;
	ibl.PrefilteredMips = kMips;
	ibl.BRDFLutSize = kSize;
	ibl.Irradiance.assign(6, std::vector<std::vector<uint8_t>>(1, std::vector<uint8_t>(4, 1)));
	ibl.Prefiltered.assign(6, std::vector<std::vector<uint8_t>>(kMips, std::vector<uint8_t>(4, 1)));
	ibl.BRDFLut.assign(4, 1);

	REQUIRE(IBLCacheIO::Save(kHash, ibl));
	const std::filesystem::path path = IBLCacheIO::GetCachePath(kHash);
	std::filesystem::resize_file(path, std::filesystem::file_size(path) - 2);

	CHECK_FALSE(IBLCacheIO::Load(kHash, kSize, kSize, kMips, kSize).has_value());
	CHECK_FALSE(std::filesystem::exists(path));
}

TEST_CASE("IBL cache eviction drops least recently used first until the cap fits", "[ibl][cache]")
{
	const std::vector<IBLCacheEntry> entries = {
	    {"a", 100, 30}, {"b", 100, 10}, {"c", 100, 20}, {"d", 100, 40}};

	CHECK(PlanIBLCacheEviction(entries, 0).empty());
	CHECK(PlanIBLCacheEviction(entries, 400).empty());
	CHECK(PlanIBLCacheEviction(entries, 1000).empty());
	CHECK(PlanIBLCacheEviction(entries, 399) == std::vector<size_t>{1});
	CHECK(PlanIBLCacheEviction(entries, 250) == std::vector<size_t>{1, 2});
	CHECK(PlanIBLCacheEviction(entries, 50) == std::vector<size_t>{1, 2, 0, 3});
	CHECK(PlanIBLCacheEviction({}, 10).empty());
}

TEST_CASE("IBL cache eviction breaks mtime ties by path", "[ibl][cache]")
{
	const std::vector<IBLCacheEntry> entries = {{"z", 10, 5}, {"a", 10, 5}, {"m", 10, 5}};
	CHECK(PlanIBLCacheEviction(entries, 20) == std::vector<size_t>{1});
	CHECK(PlanIBLCacheEviction(entries, 10) == std::vector<size_t>{1, 2});
}
