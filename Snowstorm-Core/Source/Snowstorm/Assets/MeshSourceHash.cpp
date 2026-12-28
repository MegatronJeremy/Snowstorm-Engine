#include "MeshSourceHash.hpp"

#include "Snowstorm/Assets/SourceHashIndex.hpp"
#include "Snowstorm/Utility/Hash.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <fstream>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <unordered_map>
#include <vector>

namespace Snowstorm
{
	namespace
	{
		using BufferUris = std::vector<std::string>;

		std::optional<BufferUris> ReadBufferUris(const std::filesystem::path& gltf)
		{
			std::ifstream in(gltf, std::ios::binary);
			const nlohmann::json root = nlohmann::json::parse(in, nullptr, /*allow_exceptions=*/false);
			if (!root.is_object())
			{
				return std::nullopt;
			}

			BufferUris uris;
			const auto buffers = root.find("buffers");
			if (buffers == root.end() || !buffers->is_array())
			{
				return uris;
			}
			for (const auto& buffer : *buffers)
			{
				if (!buffer.is_object() || !buffer.contains("uri") || !buffer["uri"].is_string())
				{
					continue;
				}
				// A data: URI is part of the .gltf bytes already.
				if (auto uri = buffer["uri"].get<std::string>(); !uri.starts_with("data:"))
				{
					uris.push_back(std::move(uri));
				}
			}
			return uris;
		}

		// Memoized by the .gltf's content hash: every submesh of a model asks, and parsing the document
		// each time would undo the point of a cache hit.
		std::optional<BufferUris> BufferUrisOf(const std::filesystem::path& gltf, const uint64_t gltfHash)
		{
			static std::mutex s_Mutex;
			static std::unordered_map<uint64_t, BufferUris> s_Uris;

			std::lock_guard lock(s_Mutex);
			if (const auto it = s_Uris.find(gltfHash); it != s_Uris.end())
			{
				return it->second;
			}
			auto uris = ReadBufferUris(gltf);
			if (uris)
			{
				s_Uris.emplace(gltfHash, *uris);
			}
			return uris;
		}

		std::string PercentDecode(const std::string& uri)
		{
			std::string out;
			out.reserve(uri.size());
			for (size_t i = 0; i < uri.size(); ++i)
			{
				unsigned value = 0;
				const char* hex = uri.data() + i + 1;
				if (uri[i] == '%' && i + 2 < uri.size() && std::from_chars(hex, hex + 2, value, 16).ptr == hex + 2)
				{
					out += static_cast<char>(value);
					i += 2;
					continue;
				}
				out += uri[i];
			}
			return out;
		}

		std::filesystem::path Utf8Path(const std::string& text)
		{
			return std::filesystem::path(std::u8string(text.begin(), text.end()));
		}

		// Assimp opens the uri as written, so that spelling wins. The percent-decoded one is what the glTF
		// specification means and is tried when no file has the literal name.
		std::optional<std::filesystem::path> ResolveBuffer(const std::filesystem::path& dir, const std::string& uri)
		{
			std::error_code ec;
			const auto literal = dir / Utf8Path(uri);
			if (std::filesystem::exists(literal, ec))
			{
				return literal;
			}
			try
			{
				return dir / Utf8Path(PercentDecode(uri));
			}
			catch (const std::system_error&)
			{
				// MSVC throws when the escapes decode to bytes that are not UTF-8.
				return std::nullopt;
			}
		}

		bool IsGltf(const std::filesystem::path& source)
		{
			std::string extension = source.extension().string();
			std::ranges::transform(extension, extension.begin(), [](const unsigned char c)
			                       { return static_cast<char>(std::tolower(c)); });
			return extension == ".gltf";
		}
	}

	uint64_t MeshSourceHash(const std::filesystem::path& source)
	{
		const uint64_t sourceHash = SourceHashIndex::Get().Hash(source);
		if (sourceHash == 0 || !IsGltf(source))
		{
			return sourceHash;
		}

		const auto uris = BufferUrisOf(source, sourceHash);
		if (!uris)
		{
			return 0;
		}
		if (uris->empty())
		{
			return sourceHash;
		}

		std::vector<uint64_t> hashes{sourceHash};
		for (const std::string& uri : *uris)
		{
			const auto bufferPath = ResolveBuffer(source.parent_path(), uri);
			const uint64_t bufferHash = bufferPath ? SourceHashIndex::Get().Hash(*bufferPath) : 0;
			if (bufferHash == 0)
			{
				return 0;
			}
			hashes.push_back(bufferHash);
		}
		return Hash64(hashes.data(), hashes.size() * sizeof(uint64_t));
	}
}
