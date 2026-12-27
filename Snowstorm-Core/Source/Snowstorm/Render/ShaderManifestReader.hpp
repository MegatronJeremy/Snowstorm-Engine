#pragma once

#include "Snowstorm/Render/ShaderManifest.hpp"

#include <nlohmann/json.hpp>

#include <charconv>

namespace Snowstorm
{
	// Reads what CookedManifestToJson wrote. Kept apart from ShaderManifest.hpp because the cook tool only
	// writes and builds without vcpkg.

	// nullopt for text that is not a version 1 manifest.
	[[nodiscard]] inline std::optional<CookedShaderManifest> ParseCookedManifest(const std::string_view text)
	{
		try
		{
			const nlohmann::json root = nlohmann::json::parse(text);
			CookedShaderManifest m;
			m.cookVersion = root.at("cookVersion").get<uint32_t>();
			if (m.cookVersion != 1)
				return std::nullopt;
			m.dxcId = root.at("dxcId").get<std::string>();
			for (const nlohmann::json& j : root.at("entries"))
			{
				CookedShaderEntry e;
				e.source = j.at("source").get<std::string>();
				e.stage = j.at("stage").get<std::string>();
				e.defines = j.at("defines").get<std::vector<std::string>>();
				e.debug = j.at("debug").get<bool>();
				const std::string key = j.at("key").get<std::string>();
				if (std::from_chars(key.data(), key.data() + key.size(), e.key, 16).ptr != key.data() + key.size())
					return std::nullopt;
				e.blob = j.at("blob").get<std::string>();
				e.feature = j.value("feature", "");
				e.capability = j.value("capability", "");
				m.entries.push_back(std::move(e));
			}
			return m;
		}
		catch (const nlohmann::json::exception&)
		{
			return std::nullopt;
		}
	}

	// exists without a manifest is a damaged or foreign store, which the caller reports. No store at all is normal.
	struct CookedManifestFile
	{
		bool exists = false;
		std::optional<CookedShaderManifest> manifest;
	};

	[[nodiscard]] inline CookedManifestFile LoadCookedManifest(const std::filesystem::path& storeDir)
	{
		const std::filesystem::path path = storeDir / "shaders.manifest.json";
		std::error_code ec;
		if (!std::filesystem::exists(path, ec))
			return {};
		std::ifstream in(path, std::ios::binary);
		if (!in)
			return {true, std::nullopt};
		const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		return {true, ParseCookedManifest(text)};
	}
}
