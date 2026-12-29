#pragma once

#include "Snowstorm/Render/ShaderCompile.hpp"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace Snowstorm
{
	// `stage` is "vert", "frag" or "comp" (RecipeFor). `sourcePath` is resolved by ResolveShaderSource. Both
	// return false, with `outSpv` untouched or empty, on failure. Thread-safe and device-free.

	// The cached SPIR-V of one stage in `cacheDir`, compiling it with dxc on a miss. Ignores the cooked store,
	// so AssetCook always fills `cacheDir`, with the file names and stamps the runtime produces. A miss that
	// `sharedDir` (another cache of the same layout) holds under the same key is copied instead of compiled.
	bool CompileStageFileToSpirvCache(const std::filesystem::path& cacheDir, const std::string& sourcePath,
	                                  std::string_view stage, const std::vector<std::string>& defines, bool debug,
	                                  int optLevel, std::string& outSpv, const std::filesystem::path& sharedDir = {});

	// What the runtime loads: the cooked store (#89) first, then as above.
	bool ResolveStageSpirv(const std::filesystem::path& cacheDir, const std::string& sourcePath, std::string_view stage,
	                       const std::vector<std::string>& defines, bool debug, int optLevel, std::string& outSpv);
}
