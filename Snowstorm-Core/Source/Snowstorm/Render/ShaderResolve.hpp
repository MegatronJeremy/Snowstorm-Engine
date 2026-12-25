#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Snowstorm
{
	// The order in which the runtime answers a shader request (#89): cooked store, user cache, dxc.

	enum class ShaderOrigin
	{
		Cooked,
		UserCache,
		Dxc
	};

	// Stages answered by each origin over the process lifetime. Written by compile workers.
	struct ShaderResolveStats
	{
		std::atomic<uint32_t> cookedHits{0};
		std::atomic<uint32_t> cacheHits{0};
		std::atomic<uint32_t> dxcCompiles{0};
	};

	inline ShaderResolveStats g_ShaderResolveStats;

	// Each step returns the .spv path or an empty string. `compile` may change the origin it is handed, for
	// an output another worker published while it waited. A failed request counts nowhere.
	template <class Cooked, class Cached, class Compile>
	[[nodiscard]] std::string ResolveShaderSpirv(Cooked&& cooked, Cached&& cached, Compile&& compile,
	                                             ShaderResolveStats& stats)
	{
		if (std::string path = cooked(); !path.empty())
		{
			++stats.cookedHits;
			return path;
		}
		if (std::string path = cached(); !path.empty())
		{
			++stats.cacheHits;
			return path;
		}
		ShaderOrigin origin = ShaderOrigin::Dxc;
		std::string path = compile(origin);
		if (!path.empty())
			++(origin == ShaderOrigin::UserCache ? stats.cacheHits : stats.dxcCompiles);
		return path;
	}

	// Whether the cook is meant to cover a request, so a store miss means the permutations table lacks it.
	// Debug builds, project shaders and non-default workgroup sizes are never cooked.
	[[nodiscard]] inline bool IsCookedStoreRequest(const std::string_view cookedName,
	                                               const std::vector<std::string>& defines, const bool debug)
	{
		if (debug || !cookedName.starts_with("Engine/Shaders/"))
			return false;
		for (const std::string& d : defines)
		{
			if (d.starts_with("SS_WG_"))
				return false;
		}
		return true;
	}

	[[nodiscard]] inline std::string JoinDefines(const std::vector<std::string>& defines)
	{
		std::string out;
		for (const std::string& d : defines)
			out += out.empty() ? d : " " + d;
		return out;
	}
}
