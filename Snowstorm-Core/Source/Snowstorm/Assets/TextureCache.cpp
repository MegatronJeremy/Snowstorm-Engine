#include "TextureCache.hpp"

#include "Snowstorm/Assets/AssetFileTime.hpp"
#include "Snowstorm/Render/TextureCook.hpp"

#include "Snowstorm/Utility/EnginePaths.hpp"

#include "Snowstorm/Core/Log.hpp"

#include <fstream>
#include <string>

#include <Windows.h>

namespace Snowstorm
{
	namespace
	{
		constexpr uint32_t kMagic = 0x58455453; // "STEX"
		// v2: stores the full precomputed mip chain (v1 stored only the base level). Bumping forces a
		// re-cook, which is fine — .sstex is a derived cache.
		constexpr uint32_t kVersion = 6; // +cook key in header, gamma-correct mips

		struct Header
		{
			uint32_t Magic = kMagic;
			uint32_t Version = kVersion;
			uint64_t SourceWriteTime = 0;
			uint64_t SourceHash = 0;
			uint32_t Encoding = 0; // CookedTexture::Encoding
			TextureCookKey Key;    // 4 bytes: keeps the header 8-byte aligned
			uint32_t Width = 0;
			uint32_t Height = 0;
			uint32_t MipLevels = 0;
		};
	}

	std::filesystem::path TextureCacheIO::GetCachePath(const AssetHandle handle, const TextureCookKey& key)
	{
		const auto role = static_cast<TextureRole>(key.Role);
		std::filesystem::path p = EngineAssetPath("Engine/cache/texture");
		p /= handle.ToString();
		if (role == TextureRole::Sprite)
			p += ".sprite";
		else if (role == TextureRole::Unknown && key.MipSpace == static_cast<uint8_t>(MipSpace::Linear))
			p += ".linear";
		p += ".sstex";
		return p;
	}

	std::optional<CookedTexture> TextureCacheIO::Load(const AssetHandle handle, const std::filesystem::path& sourcePath,
	                                                  const TextureCookKey& key)
	{
		const auto path = GetCachePath(handle, key);

		std::ifstream in(path, std::ios::binary);
		if (!in.is_open())
			return std::nullopt;

		Header h{};
		in.read(reinterpret_cast<char*>(&h), sizeof(h));
		if (!in || h.Magic != kMagic || h.Version != kVersion || !(h.Key == key))
			return std::nullopt;

		if (!SourceIsUnchanged(sourcePath, h.SourceWriteTime, h.SourceHash)) // source changed -> re-decode
			return std::nullopt;

		if (h.Width == 0 || h.Height == 0 || h.MipLevels == 0)
			return std::nullopt;

		CookedTexture tex;
		tex.Width = h.Width;
		tex.Height = h.Height;
		tex.Levels.resize(h.MipLevels);

		tex.Format = static_cast<CookedTexture::Encoding>(h.Encoding);

		// Each level is length-prefixed (u64) so a malformed file can't be mistaken for valid data.
		for (uint32_t i = 0; i < h.MipLevels; ++i)
		{
			uint64_t byteCount = 0;
			in.read(reinterpret_cast<char*>(&byteCount), sizeof(byteCount));
			if (!in || byteCount == 0)
				return std::nullopt;
			tex.Levels[i].resize(byteCount);
			in.read(reinterpret_cast<char*>(tex.Levels[i].data()), static_cast<std::streamsize>(byteCount));
		}

		if (!in)
		{
			SS_CORE_WARN("TextureCache: cooked blob {} was truncated/unreadable; will re-decode.", path.string());
			return std::nullopt;
		}

		return tex;
	}

	bool TextureCacheIO::Save(const AssetHandle handle, const std::filesystem::path& sourcePath, const CookedTexture& tex,
	                          const TextureCookKey& key)
	{
		if (tex.Levels.empty() || tex.Width == 0 || tex.Height == 0)
			return false;

		const auto path = GetCachePath(handle, key);
		std::error_code ec;
		std::filesystem::create_directories(path.parent_path(), ec);

		Header h{};
		h.SourceWriteTime = GetFileWriteTimeU64(sourcePath);
		h.SourceHash = HashFileContents(sourcePath);
		h.Key = key;
		h.Width = tex.Width;
		h.Height = tex.Height;
		h.MipLevels = tex.MipLevels();
		h.Encoding = static_cast<uint32_t>(tex.Format);

		// Private to this writer: two cooks of one texture can run at once, and a shared temp would mix their bytes.
		const auto tmp = path.string() + "." + std::to_string(GetCurrentProcessId()) + "." + std::to_string(GetCurrentThreadId()) + ".tmp";
		{
			std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
			if (!out.is_open())
				return false;
			out.write(reinterpret_cast<const char*>(&h), sizeof(h));
			for (const auto& level : tex.Levels)
			{
				const uint64_t byteCount = level.size();
				out.write(reinterpret_cast<const char*>(&byteCount), sizeof(byteCount));
				out.write(reinterpret_cast<const char*>(level.data()), static_cast<std::streamsize>(byteCount));
			}
			if (!out)
			{
				out.close();
				std::filesystem::remove(tmp, ec);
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
		if (ec)
		{
			std::error_code removeError;
			std::filesystem::remove(tmp, removeError);
		}
		return !ec;
	}
}
