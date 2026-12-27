#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace Snowstorm
{
	// The recipe that turns one HLSL stage into SPIR-V: the dxc command line and the cache key. Pure, with
	// no engine services, so the runtime and a future cook tool share one definition and cannot drift.

	// 64-bit FNV-1a with the same non-standard default seed as Hash64 (see Utility/Hash.hpp), continuing from `seed`.
	[[nodiscard]] inline uint64_t ShaderHash64(const void* data, const size_t size, uint64_t seed = 1469598103934665603ull)
	{
		const auto* p = static_cast<const uint8_t*>(data);
		uint64_t h = seed;
		for (size_t i = 0; i < size; ++i)
		{
			h ^= p[i];
			h *= 1099511628211ull;
		}
		return h;
	}

	[[nodiscard]] inline std::string ShaderKeyToHex(const uint64_t v)
	{
		char buf[17]{};
		std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(v));
		return {buf};
	}

	// Appends one length-prefixed field to a running key. The prefix keeps field boundaries in the hash
	// ("ab","c" differs from "a","bc") and the chaining makes the result order-sensitive.
	[[nodiscard]] inline uint64_t ShaderKeyAppend(const uint64_t acc, const std::string_view field)
	{
		const uint64_t len = field.size();
		return ShaderHash64(field.data(), field.size(), ShaderHash64(&len, sizeof(len), acc));
	}

	// Folds one include header into the running headers hash; callers pass headers in sorted name order.
	[[nodiscard]] inline uint64_t ShaderHeaderAppend(const uint64_t acc, const std::string_view name,
	                                                 const std::string_view text)
	{
		return ShaderKeyAppend(ShaderKeyAppend(acc, name), text);
	}

	// dxc optimization level. kShaderOptDefault passes no -O flag, which is dxc's own default (-O3); 0..3 emit
	// -O0..-O3. Out of range reads as the default, so a bad CVar value cannot produce an unknown flag.
	constexpr int kShaderOptDefault = -1;

	[[nodiscard]] inline std::string ShaderOptFlag(const int optLevel)
	{
		return optLevel >= 0 && optLevel <= 3 ? "-O" + std::to_string(optLevel) : std::string{};
	}

	// Cache key (v5) for one stage. headersHash covers every Include/*.hlsli (ShaderHeaderAppend); flagsTag
	// names the stage profile and flag set. Fields are length-prefixed and chained, so define order matters
	// and a define repeated twice does not cancel (the v4 XOR-fold did both).
	[[nodiscard]] inline uint64_t ComputeShaderKey(const std::string_view sourceText, const uint64_t headersHash,
	                                               const std::string_view flagsTag,
	                                               const std::vector<std::string>& defines, const bool debug,
	                                               const int optLevel = kShaderOptDefault)
	{
		uint64_t h = 1469598103934665603ull;
		h = ShaderKeyAppend(h, sourceText);
		const std::string_view headers(reinterpret_cast<const char*>(&headersHash), sizeof(headersHash));
		h = ShaderKeyAppend(h, headers);
		h = ShaderKeyAppend(h, flagsTag);
		for (const std::string& def : defines)
			h = ShaderKeyAppend(h, def);
		h = ShaderKeyAppend(h, debug ? "Od" : "");
		// Appended only for an explicit level, so the default keeps every existing cache entry valid.
		if (const std::string opt = ShaderOptFlag(optLevel); !debug && !opt.empty())
			h = ShaderKeyAppend(h, opt);
		return h;
	}

	struct ShaderStageRecipe
	{
		const wchar_t* profile;
		const char* flagsTag; // keys the stage profile and flag set, see ComputeShaderKey
	};

	// stage is "vert", "frag" or "comp"; anything else reads as compute.
	[[nodiscard]] inline ShaderStageRecipe RecipeFor(const std::string_view stage)
	{
		if (stage == "vert")
			return {L"vs_6_5", "v5_vulkan1.2_dxlayout_Zpr_preservebind_vs65"};
		if (stage == "frag")
			return {L"ps_6_5", "v5_vulkan1.2_dxlayout_Zpr_preservebind_ps65"};
		return {L"cs_6_5", "v5_vulkan1.2_dxlayout_Zpr_preservebind_cs65"};
	}

	// 'Mesh.vert.hlsl' is "vert", 'X.frag.hlsl' is "frag", anything else is "comp".
	[[nodiscard]] inline std::string ShaderStageName(const std::filesystem::path& source)
	{
		const std::string stage = source.stem().extension().string();
		if (stage == ".vert")
			return "vert";
		return stage == ".frag" ? "frag" : "comp";
	}

	// Text mode, so the runtime and the cook hash the same characters whatever the checkout's line endings.
	[[nodiscard]] inline std::string ReadShaderText(const std::filesystem::path& p)
	{
		std::ifstream in(p, std::ios::in);
		if (!in.is_open())
			return {};
		std::stringstream ss;
		ss << in.rdbuf();
		return ss.str();
	}

	// Hash of every .hlsli in `includeDir`, so editing a shared header (e.g. a cbuffer layout) invalidates
	// every dependent stage. Hashing them all is a smaller version of a #include dependency parse that
	// cannot miss an edit. 0 when the directory does not exist.
	[[nodiscard]] inline uint64_t HashShaderHeaders(const std::filesystem::path& includeDir)
	{
		std::error_code ec;
		std::vector<std::filesystem::path> headers;
		for (const auto& entry : std::filesystem::directory_iterator(includeDir, ec))
		{
			if (entry.is_regular_file() && entry.path().extension() == ".hlsli")
				headers.push_back(entry.path());
		}
		std::sort(headers.begin(), headers.end());

		uint64_t h = 0;
		for (const auto& header : headers)
			h = ShaderHeaderAppend(h, header.filename().string(), ReadShaderText(header));
		return h;
	}

	// Identity of the compiler in use: a hash of dxc.exe and the dxcompiler.dll beside it (the driver alone
	// does not change across compiler releases). Empty when there is no dxc.
	[[nodiscard]] inline std::string ShaderDxcId(const std::filesystem::path& dxcExe)
	{
		uint64_t h = 0;
		for (const std::filesystem::path& file : {dxcExe, dxcExe.parent_path() / "dxcompiler.dll"})
		{
			// Sized read: the compiler DLL is tens of MB, too slow to take one character at a time.
			std::error_code ec;
			const auto size = std::filesystem::file_size(file, ec);
			std::ifstream in(file, std::ios::binary);
			std::string bytes(ec ? 0 : static_cast<size_t>(size), '\0');
			if (ec || !in.read(bytes.data(), static_cast<std::streamsize>(bytes.size())))
			{
				if (file == dxcExe)
					return {};
				continue;
			}
			h = ShaderKeyAppend(h, bytes);
		}
		return ShaderKeyToHex(h);
	}

	struct DxcRequest
	{
		std::wstring dxcExe;
		std::wstring profile; // e.g. L"ps_6_5"
		std::wstring input;
		std::wstring output;
		std::wstring includeDir;
		std::vector<std::string> defines; // ASCII macro names, optionally NAME=VALUE
		bool debug = false;
		int optLevel = kShaderOptDefault; // ignored when debug (-Od)
	};

	// Full command line, executable included. Flag rationale:
	//  -enable-16bit-types: float16_t for the SS_FP16 permutation; without it the type widens to fp32.
	//  -fspv-preserve-bindings: the reflected layout must not depend on the optimization level, or flipping
	//    render.shaders.debug would change descriptor layouts the pipeline hot-reload cannot swap.
	//  debug: -Zi -Od, plus -fspv-debug=vulkan-with-source unless SS_RAYTRACING is defined (dxc crashes
	//    combining that debug info with inline ray query).
	[[nodiscard]] inline std::wstring BuildDxcCommandLine(const DxcRequest& r)
	{
		const auto quote = [](const std::wstring& s)
		{ return L"\"" + s + L"\""; };

		std::wstring cmd = quote(r.dxcExe);
		cmd += L" -spirv -E main -T ";
		cmd += r.profile;
		cmd += L" -fspv-target-env=vulkan1.2 -fvk-use-dx-layout -Zpr";
		cmd += L" -enable-16bit-types";
		cmd += L" -fspv-preserve-bindings";
		if (!r.debug)
		{
			const std::string opt = ShaderOptFlag(r.optLevel);
			if (!opt.empty())
				cmd += L" " + std::wstring(opt.begin(), opt.end());
		}

		bool rayTracing = false;
		for (const std::string& def : r.defines)
		{
			cmd += L" -D ";
			cmd += std::wstring(def.begin(), def.end());
			if (def == "SS_RAYTRACING=1" || def == "SS_RAYTRACING")
				rayTracing = true;
		}

		if (r.debug)
		{
			cmd += L" -Zi -Od";
			if (!rayTracing)
				cmd += L" -fspv-debug=vulkan-with-source";
		}

		cmd += L" -I " + quote(r.includeDir);
		cmd += L" -Fo " + quote(r.output);
		cmd += L" " + quote(r.input);
		return cmd;
	}
}
