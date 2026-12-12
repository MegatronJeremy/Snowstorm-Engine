#include "IBLCache.hpp"

#include "Snowstorm/Utility/EnginePaths.hpp"

#include "Snowstorm/Core/Log.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>

namespace Snowstorm
{
	namespace
	{
		constexpr uint32_t kMagic = 0x4C424953; // "SIBL"
		constexpr uint32_t kVersion = 1;

		struct Header
		{
			uint32_t Magic = kMagic;
			uint32_t Version = kVersion;
			uint64_t EnvHash = 0;
			uint32_t IrradianceSize = 0;
			uint32_t PrefilteredSize = 0;
			uint32_t PrefilteredMips = 0;
			uint32_t BRDFLutSize = 0;
		};

		// FNV-1a over a raw byte range.
		void HashBytes(uint64_t& h, const void* data, size_t size)
		{
			const auto* p = static_cast<const uint8_t*>(data);
			for (size_t i = 0; i < size; ++i)
			{
				h ^= p[i];
				h *= 0x100000001b3ull;
			}
		}

		// Read a length-prefixed (u64) byte blob. Returns false on truncation / zero length.
		bool ReadBlob(std::ifstream& in, std::vector<uint8_t>& out)
		{
			uint64_t byteCount = 0;
			in.read(reinterpret_cast<char*>(&byteCount), sizeof(byteCount));
			if (!in || byteCount == 0)
			{
				return false;
			}
			out.resize(byteCount);
			in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(byteCount));
			return static_cast<bool>(in);
		}

		void WriteBlob(std::ofstream& out, const std::vector<uint8_t>& blob)
		{
			const uint64_t byteCount = blob.size();
			out.write(reinterpret_cast<const char*>(&byteCount), sizeof(byteCount));
			out.write(reinterpret_cast<const char*>(blob.data()), static_cast<std::streamsize>(byteCount));
		}
	}

	uint64_t HashIBLEnvironment(const EnvironmentDataBlock& env, const LightDataBlock& lights)
	{
		uint64_t h = 0xcbf29ce484222325ull; // FNV-1a offset basis

		// Sky/ground drive the captured env cube; SkyIntensity scales it. These are the exact fields the
		// capture pass reads (IBLBakePass CaptureParams).
		HashBytes(h, &env.SkyZenithColor, sizeof(env.SkyZenithColor));
		HashBytes(h, &env.SkyHorizonColor, sizeof(env.SkyHorizonColor));
		HashBytes(h, &env.GroundColor, sizeof(env.GroundColor));
		HashBytes(h, &env.SkyIntensity, sizeof(env.SkyIntensity));

		// The primary directional light (sun) is baked into the captured sky. LightCount == 0 => no sun; hash a
		// sentinel so a sun-less env keys differently from one with a zeroed sun. When present, hash the same
		// direction/color/intensity the bake uses (Lights[0]).
		const bool haveSun = lights.LightCount > 0;
		HashBytes(h, &haveSun, sizeof(haveSun));
		if (haveSun)
		{
			const GPUDirectionalLight& sun = lights.Lights[0];
			HashBytes(h, &sun.Direction, sizeof(sun.Direction));
			HashBytes(h, &sun.Color, sizeof(sun.Color));
			HashBytes(h, &sun.Intensity, sizeof(sun.Intensity));
		}

		return h;
	}

	bool IsAllZero(const CookedIBL& ibl)
	{
		const auto zero = [](const std::vector<uint8_t>& blob)
		{ return std::all_of(blob.begin(), blob.end(), [](const uint8_t b)
			                 { return b == 0; }); };
		const auto levelsZero = [&](const std::vector<std::vector<std::vector<uint8_t>>>& faces)
		{
			return std::all_of(faces.begin(), faces.end(),
			                   [&](const std::vector<std::vector<uint8_t>>& mips)
			                   { return std::all_of(mips.begin(), mips.end(), zero); });
		};
		return zero(ibl.BRDFLut) && levelsZero(ibl.Irradiance) && levelsZero(ibl.Prefiltered);
	}

	std::filesystem::path IBLCacheIO::GetCachePath(const uint64_t envHash)
	{
		char name[17];
		std::snprintf(name, sizeof(name), "%016llx", static_cast<unsigned long long>(envHash));
		std::filesystem::path p = EngineAssetPath("Engine/cache/ibl");
		p /= name;
		p += ".ssibl";
		return p;
	}

	namespace
	{
		std::optional<CookedIBL> ReadIBLFile(const std::filesystem::path& path, const uint64_t envHash,
		                                     const uint32_t irradianceSize, const uint32_t prefilteredSize,
		                                     const uint32_t prefilteredMips, const uint32_t brdfLutSize)
		{
			std::ifstream in(path, std::ios::binary);
			if (!in.is_open())
			{
				return std::nullopt;
			}

			Header h{};
			in.read(reinterpret_cast<char*>(&h), sizeof(h));
			if (!in || h.Magic != kMagic || h.Version != kVersion || h.EnvHash != envHash)
			{
				return std::nullopt;
			}

			// Guard against a file baked with a different resolution config (e.g. a constant changed). Treat a
			// dimension mismatch as a miss so the caller re-bakes at the current config.
			if (h.IrradianceSize != irradianceSize || h.PrefilteredSize != prefilteredSize ||
			    h.PrefilteredMips != prefilteredMips || h.BRDFLutSize != brdfLutSize)
			{
				return std::nullopt;
			}

			CookedIBL ibl;
			ibl.IrradianceSize = h.IrradianceSize;
			ibl.PrefilteredSize = h.PrefilteredSize;
			ibl.PrefilteredMips = h.PrefilteredMips;
			ibl.BRDFLutSize = h.BRDFLutSize;

			// Irradiance: 6 faces, 1 mip each.
			ibl.Irradiance.assign(6, std::vector<std::vector<uint8_t>>(1));
			for (uint32_t f = 0; f < 6; ++f)
			{
				if (!ReadBlob(in, ibl.Irradiance[f][0]))
				{
					return std::nullopt;
				}
			}

			// Prefiltered: 6 faces, PrefilteredMips mips each.
			ibl.Prefiltered.assign(6, std::vector<std::vector<uint8_t>>(prefilteredMips));
			for (uint32_t f = 0; f < 6; ++f)
			{
				for (uint32_t m = 0; m < prefilteredMips; ++m)
				{
					if (!ReadBlob(in, ibl.Prefiltered[f][m]))
					{
						return std::nullopt;
					}
				}
			}

			if (!ReadBlob(in, ibl.BRDFLut))
			{
				return std::nullopt;
			}

			if (!in)
			{
				SS_CORE_WARN("IBLCache: blob {} was truncated/unreadable; will re-bake.", path.string());
				return std::nullopt;
			}

			if (IsAllZero(ibl))
			{
				SS_CORE_WARN("IBLCache: blob {} holds no texel data; will re-bake.", path.string());
				return std::nullopt;
			}

			return ibl;
		}
	}

	std::optional<CookedIBL> IBLCacheIO::Load(const uint64_t envHash, const uint32_t irradianceSize,
	                                          const uint32_t prefilteredSize, const uint32_t prefilteredMips,
	                                          const uint32_t brdfLutSize)
	{
		const auto path = GetCachePath(envHash);
		std::error_code ec;
		if (!std::filesystem::exists(path, ec))
		{
			return std::nullopt;
		}

		auto ibl = ReadIBLFile(path, envHash, irradianceSize, prefilteredSize, prefilteredMips, brdfLutSize);
		if (ibl)
		{
			std::filesystem::last_write_time(path, std::filesystem::file_time_type::clock::now(), ec);
		}
		else
		{
			// A rejected blob is replaced only if its exact environment is baked again; otherwise it lingers forever.
			std::filesystem::remove(path, ec);
		}
		return ibl;
	}

	std::vector<size_t> PlanIBLCacheEviction(const std::vector<IBLCacheEntry>& entries, const uint64_t capBytes)
	{
		std::vector<size_t> evict;
		if (capBytes == 0)
		{
			return evict;
		}

		uint64_t total = 0;
		std::vector<size_t> order(entries.size());
		for (size_t i = 0; i < entries.size(); ++i)
		{
			total += entries[i].Bytes;
			order[i] = i;
		}
		std::sort(order.begin(), order.end(), [&](const size_t a, const size_t b)
		          { return entries[a].LastUse != entries[b].LastUse ? entries[a].LastUse < entries[b].LastUse
			                                                        : entries[a].Path < entries[b].Path; });
		for (const size_t i : order)
		{
			if (total <= capBytes)
			{
				break;
			}
			total -= entries[i].Bytes;
			evict.push_back(i);
		}
		return evict;
	}

	size_t IBLCacheIO::EvictToCap(const uint64_t capBytes)
	{
		std::error_code ec;
		std::vector<IBLCacheEntry> entries;
		for (std::filesystem::directory_iterator it(GetCachePath(0).parent_path(), ec), end; !ec && it != end;
		     it.increment(ec))
		{
			if (it->path().extension() != ".ssibl")
			{
				continue;
			}
			std::error_code fileEc;
			const auto bytes = it->file_size(fileEc);
			const auto time = it->last_write_time(fileEc);
			if (!fileEc)
			{
				entries.push_back({it->path(), bytes, time.time_since_epoch().count()});
			}
		}

		size_t removed = 0;
		for (const size_t i : PlanIBLCacheEviction(entries, capBytes))
		{
			if (std::filesystem::remove(entries[i].Path, ec))
			{
				++removed;
			}
		}
		return removed;
	}

	bool IBLCacheIO::Save(const uint64_t envHash, const CookedIBL& ibl)
	{
		if (ibl.Irradiance.size() != 6 || ibl.Prefiltered.size() != 6 || ibl.BRDFLut.empty())
		{
			return false;
		}

		const auto path = GetCachePath(envHash);
		if (IsAllZero(ibl))
		{
			SS_CORE_ERROR("IBLCache: refusing to save {}: the readback is all zero, so it was mapped before the GPU wrote it.",
			              path.string());
			return false;
		}
		std::error_code ec;
		std::filesystem::create_directories(path.parent_path(), ec);

		Header h{};
		h.EnvHash = envHash;
		h.IrradianceSize = ibl.IrradianceSize;
		h.PrefilteredSize = ibl.PrefilteredSize;
		h.PrefilteredMips = ibl.PrefilteredMips;
		h.BRDFLutSize = ibl.BRDFLutSize;

		const auto tmp = path.string() + ".tmp";
		{
			std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
			if (!out.is_open())
			{
				return false;
			}
			out.write(reinterpret_cast<const char*>(&h), sizeof(h));

			for (uint32_t f = 0; f < 6; ++f)
			{
				WriteBlob(out, ibl.Irradiance[f][0]);
			}
			for (uint32_t f = 0; f < 6; ++f)
			{
				for (uint32_t m = 0; m < ibl.PrefilteredMips; ++m)
				{
					WriteBlob(out, ibl.Prefiltered[f][m]);
				}
			}
			WriteBlob(out, ibl.BRDFLut);

			if (!out)
			{
				return false;
			}
		}

		std::filesystem::rename(tmp, path, ec);
		if (ec)
		{
			std::filesystem::remove(path, ec);
			ec.clear();
			std::filesystem::rename(tmp, path, ec);
		}
		return !ec;
	}
}
