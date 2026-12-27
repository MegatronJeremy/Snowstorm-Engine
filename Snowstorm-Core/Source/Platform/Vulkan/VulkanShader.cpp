#include "VulkanShader.hpp"

#include "Snowstorm/Utility/EnginePaths.hpp"

#include "Snowstorm/Core/EngineCVars.hpp"
#include "Snowstorm/Core/Log.hpp"
#include "Snowstorm/Render/Renderer.hpp"
#include "Snowstorm/Render/ShaderCompile.hpp"
#include "Snowstorm/Render/ShaderManifestReader.hpp"
#include "Snowstorm/Render/ShaderResolve.hpp"
#include "Snowstorm/Render/SpirvBlobValidation.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <iterator>
#include <mutex>
#include <optional>
#include <sstream>
#include <unordered_map>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

namespace Snowstorm
{
	namespace fs = std::filesystem;

	namespace
	{
		fs::path GetDxcExePath()
		{
			return GetEngineRoot() / "Tools" / "dxc" / "dxc.exe";
		}

		fs::path GetShaderCacheDir()
		{
			return GetEngineRoot() / "Engine" / "cache" / "shaders";
		}

		bool RunProcessCaptureExitCode(const std::wstring& exePath,
		                               const std::wstring& cmdLine,
		                               DWORD& outExitCode,
		                               std::string& outCombinedOutput)
		{
			outCombinedOutput.clear();

			SECURITY_ATTRIBUTES sa{};
			sa.nLength = sizeof(sa);
			sa.bInheritHandle = TRUE;
			sa.lpSecurityDescriptor = nullptr;

			HANDLE readPipe = nullptr;
			HANDLE writePipe = nullptr;

			if (!CreatePipe(&readPipe, &writePipe, &sa, 0))
			{
				const DWORD err = GetLastError();
				SS_CORE_ERROR("CreatePipe failed. Win32 error={}", static_cast<uint32_t>(err));
				return false;
			}

			// Ensure the read end is NOT inherited (only the write end should be inherited by the child)
			if (!SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0))
			{
				const DWORD err = GetLastError();
				SS_CORE_ERROR("SetHandleInformation failed. Win32 error={}", static_cast<uint32_t>(err));
				CloseHandle(readPipe);
				CloseHandle(writePipe);
				return false;
			}

			// Without an explicit list the child inherits every inheritable handle in the process, and shader
			// workers compile concurrently: one worker's dxc then holds another worker's open .spv files (the
			// CRT opens them inheritable) for its lifetime, and that worker's publishing rename fails.
			SIZE_T attrSize = 0;
			InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
			std::vector<char> attrStorage(attrSize);
			auto* attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrStorage.data());
			HANDLE inherited[] = {writePipe};
			if (!InitializeProcThreadAttributeList(attrs, 1, 0, &attrSize) ||
			    !UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof(inherited), nullptr, nullptr))
			{
				const DWORD err = GetLastError();
				SS_CORE_ERROR("Restricting inherited handles failed. Win32 error={}", static_cast<uint32_t>(err));
				CloseHandle(readPipe);
				CloseHandle(writePipe);
				return false;
			}

			STARTUPINFOEXW si{};
			si.StartupInfo.cb = sizeof(si);
			si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
			si.StartupInfo.hStdInput = nullptr;
			si.StartupInfo.hStdOutput = writePipe;
			si.StartupInfo.hStdError = writePipe; // combined output
			si.lpAttributeList = attrs;

			PROCESS_INFORMATION pi{};

			std::vector<wchar_t> mutableCmd(cmdLine.begin(), cmdLine.end());
			mutableCmd.push_back(L'\0');

			const BOOL ok = CreateProcessW(
			    exePath.c_str(),
			    mutableCmd.data(),
			    nullptr, nullptr,
			    TRUE, // inherit handles: only the ones in the attribute list
			    CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT,
			    nullptr,
			    nullptr,
			    &si.StartupInfo, &pi);
			DeleteProcThreadAttributeList(attrs);

			// Parent no longer needs the write end
			CloseHandle(writePipe);
			writePipe = nullptr;

			if (!ok)
			{
				const DWORD err = GetLastError();
				SS_CORE_ERROR("Failed to run process. Win32 error={}", static_cast<uint32_t>(err));
				CloseHandle(readPipe);
				return false;
			}

			// Read output while the process runs (simple blocking loop)
			std::string output;
			output.reserve(4096);

			char buffer[4096];
			for (;;)
			{
				DWORD bytesAvailable = 0;
				if (!PeekNamedPipe(readPipe, nullptr, 0, nullptr, &bytesAvailable, nullptr))
				{
					break;
				}

				if (bytesAvailable > 0)
				{
					DWORD bytesRead = 0;
					const DWORD toRead = (bytesAvailable < sizeof(buffer)) ? bytesAvailable : static_cast<DWORD>(sizeof(buffer));
					if (ReadFile(readPipe, buffer, toRead, &bytesRead, nullptr) && bytesRead > 0)
					{
						output.append(buffer, buffer + bytesRead);
						continue;
					}
				}

				// If no output is available, see if process ended.
				const DWORD waitRes = WaitForSingleObject(pi.hProcess, 10);
				if (waitRes == WAIT_OBJECT_0)
				{
					// Drain remaining output
					for (;;)
					{
						DWORD bytesRead = 0;
						if (!ReadFile(readPipe, buffer, static_cast<DWORD>(sizeof(buffer)), &bytesRead, nullptr) || bytesRead == 0)
							break;
						output.append(buffer, buffer + bytesRead);
					}
					break;
				}
			}

			DWORD exitCode = 1;
			GetExitCodeProcess(pi.hProcess, &exitCode);

			CloseHandle(readPipe);
			readPipe = nullptr;

			CloseHandle(pi.hThread);
			CloseHandle(pi.hProcess);

			outExitCode = exitCode;
			outCombinedOutput = std::move(output);
			return true;
		}

		bool CompileStageWithDxc(const fs::path& dxcExe,
		                         const fs::path& inputHlsl,
		                         const fs::path& outputSpv,
		                         const wchar_t* profile,
		                         const ShaderDefines& defines,
		                         bool debug, int optLevel)
		{
			const std::wstring exe = dxcExe.wstring();
			const std::wstring out = outputSpv.wstring();

			// Include base is the shaders root; shaders reference headers as "Include/Foo.hlsli", relative to
			// the file so the IDE resolves them too. -I is a fallback.
			DxcRequest request;
			request.dxcExe = exe;
			request.profile = profile;
			request.input = inputHlsl.wstring();
			request.output = out;
			request.includeDir = (GetEngineRoot() / "Engine" / "Shaders").wstring();
			request.defines = defines;
			request.debug = debug;
			request.optLevel = optLevel;
			const std::wstring cmd = BuildDxcCommandLine(request);

			DWORD exitCode = 1;
			std::string dxcOutput;

			if (!RunProcessCaptureExitCode(exe, cmd, exitCode, dxcOutput))
				return false;

			// Log output if DXC said anything (warnings etc.)
			if (!dxcOutput.empty())
			{
				// If you prefer, you can gate this to only failures.
				SS_CORE_INFO("DXC output:\n{}", dxcOutput);
			}

			if (exitCode != 0)
			{
				// Explicit narrowing for the (ASCII) command line, only for this error log.
				std::string narrowCmd;
				narrowCmd.reserve(cmd.size());
				for (const wchar_t wc : cmd)
					narrowCmd.push_back(static_cast<char>(wc));
				SS_CORE_ERROR("DXC failed (exit code {}). Command: {}", static_cast<uint32_t>(exitCode), narrowCmd);
				return false;
			}

			if (!fs::exists(outputSpv))
			{
				SS_CORE_ERROR("DXC reported success but output file does not exist: {}", outputSpv.string());
				return false;
			}

			return true;
		}

		fs::path StampPathFor(const fs::path& spv)
		{
			return fs::path(spv.string() + ".key");
		}

		// True when the cached blob passes ValidateCachedSpirv against `key`. With `removeRejected` a failing blob
		// and its stamp are deleted so the caller recompiles; a stale or damaged module must never reach
		// vkCreateShaderModule. Only call with `removeRejected` under the per-path compile lock: an unlocked
		// caller can see another worker's blob mid-publish and would delete a good file.
		bool CachedSpirvIsValid(const fs::path& spv, const uint64_t key, const bool removeRejected)
		{
			std::error_code ec;
			if (!fs::exists(spv, ec))
				return false;
			std::ifstream in(spv, std::ios::binary);
			const std::string blob((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
			std::optional<std::string> stamp;
			if (std::ifstream sin(StampPathFor(spv), std::ios::binary); sin)
				stamp = std::string((std::istreambuf_iterator<char>(sin)), std::istreambuf_iterator<char>());
			const BlobCheck check = ValidateCachedSpirv(blob.data(), blob.size(), key, stamp);
			if (check == BlobCheck::Ok)
				return true;
			if (removeRejected)
			{
				SS_CORE_WARN("Cached SPIR-V {} rejected (check {}); recompiling", spv.string(), static_cast<int>(check));
				fs::remove(spv, ec);
				fs::remove(StampPathFor(spv), ec);
			}
			return false;
		}

		// Stamps the bytes of `blobFile` (the private tmp, before it is renamed into place) at the stamp path of
		// `spv`. Published BEFORE the blob rename so a blob is never visible without its stamp.
		void WriteSpirvStamp(const fs::path& blobFile, const fs::path& spv, const uint64_t key)
		{
			std::ifstream in(blobFile, std::ios::binary);
			const std::string blob((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
			const fs::path stampPath = StampPathFor(spv);
			const fs::path tmp = fs::path(stampPath.string() + ".tmp");
			{
				std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
				out << SerializeBlobStamp(MakeBlobStamp(key, blob.data(), blob.size()));
			}
			std::error_code ec;
			fs::rename(tmp, stampPath, ec);
			if (ec)
				fs::remove(tmp, ec);
		}

		// Runs dxc into the user cache. Returns the .spv path, empty on failure. `origin` turns into UserCache
		// when another worker published the same output first.
		std::string CompileIntoUserCache(const std::string& sourcePath, const fs::path& srcPath, const fs::path& outSpvPath,
		                                 const uint64_t h, const wchar_t* profile, const ShaderDefines& defines,
		                                 const bool debug, const int optLevel, ShaderOrigin& origin)
		{
			// dxc is only needed to COMPILE, so it is checked here: a run served by the cooked store or a warm
			// cache does not need it.
			const fs::path dxcExe = GetDxcExePath();
			if (!fs::exists(dxcExe))
			{
				SS_CORE_ERROR("DXC not found at {} (needed to compile {}; no cooked or cached SPIR-V for it)",
				              dxcExe.string(), sourcePath);
				return {};
			}
			std::error_code dirEc;
			fs::create_directories(outSpvPath.parent_path(), dirEc);

			// Now that shader compilation runs on JobSystem workers, the SAME output .spv can be requested by
			// two workers at once — e.g. Mesh.vert.hlsl is shared by the DefaultLit and Mandelbrot pipelines,
			// so both hash to the identical output path. Two dxc.exe processes writing that file concurrently
			// corrupt it / fail. Serialize per output path: hold a per-key lock across the exists-check +
			// compile, so the first compiles and the second sees the finished file. A global map of these
			// locks is guarded by its own mutex. (Keyed by the full output path, so distinct shaders never
			// contend.)
			static std::mutex s_MapMutex;
			static std::unordered_map<std::string, std::unique_ptr<std::mutex>> s_PathLocks;
			std::mutex* pathLock = nullptr;
			{
				std::lock_guard mapLock(s_MapMutex);
				auto& slot = s_PathLocks[outSpvPath.string()];
				if (!slot)
				{
					slot = std::make_unique<std::mutex>();
				}
				pathLock = slot.get();
			}

			std::lock_guard compileLock(*pathLock);

			// Re-check under the lock: another worker may have finished this exact output while we waited.
			if (CachedSpirvIsValid(outSpvPath, h, true))
			{
				origin = ShaderOrigin::UserCache;
				return outSpvPath.string();
			}

			// Compile the real source file directly (DXC resolves #include via -I; the file is unmodified).
			// dxc writes -Fo incrementally, and the unlocked fs::exists fast path above (plus a concurrent
			// process, or a killed earlier run) would treat a half-written file as a finished one. So dxc
			// writes a private temp and the finished file is renamed into place, which readers see whole or
			// not at all.
			const std::string tmpSuffix = "." + std::to_string(GetCurrentProcessId()) + "." + std::to_string(GetCurrentThreadId()) + ".tmp";
			const fs::path tmpSpvPath = outSpvPath.string() + tmpSuffix;
			std::error_code ec;
			fs::remove(tmpSpvPath, ec);
			if (!CompileStageWithDxc(dxcExe, srcPath, tmpSpvPath, profile, defines, debug, optLevel))
			{
				fs::remove(tmpSpvPath, ec);
				return {};
			}
			// Stamp first, blob second: the stamp is derived from the tmp bytes, and the unlocked validator treats
			// a stamp without a blob as a miss but a blob without a stamp as corrupt.
			WriteSpirvStamp(tmpSpvPath, outSpvPath, h);
			fs::rename(tmpSpvPath, outSpvPath, ec);
			if (ec)
			{
				// Windows rename fails if another process won the race and the target is in use; the
				// content is identical by construction, so the existing file is the result.
				fs::remove(tmpSpvPath, ec);
				if (!fs::exists(outSpvPath))
				{
					SS_CORE_ERROR("Could not publish compiled shader {}", outSpvPath.string());
					return {};
				}
			}

			return outSpvPath.string();
		}

		fs::path GetCookedShaderDir()
		{
			return GetEngineRoot() / "Engine" / "cooked" / "shaders";
		}

		// Read once: the store is written only by the cook tool, before the run.
		const std::optional<CookedShaderManifest>& GetCookedManifest()
		{
			static const std::optional<CookedShaderManifest> s_Manifest = []
			{
				CookedManifestFile file = LoadCookedManifest(GetCookedShaderDir());
				if (file.exists && !file.manifest)
					SS_CORE_WARN("Ignoring the cooked shader store: {} has no readable version 1 shaders.manifest.json",
					             GetCookedShaderDir().string());
				return std::move(file.manifest);
			}();
			return s_Manifest;
		}

		// The key does not cover the compiler, so with sources present a store cooked by another dxc is skipped.
		// Takes the one manifest of GetCookedManifest, so the answer is computed once. Strict mode raises the
		// report to an error because it stands in for the per-stage misses.
		bool CookedByCurrentDxc(const CookedShaderManifest& m)
		{
			static const bool s_Matches = [&m]
			{
				const std::string dxcId = ShaderDxcId(GetDxcExePath());
				if (dxcId.empty() || dxcId == m.dxcId)
					return true;
				const std::string message = "Ignoring the cooked shader store: cooked by dxc " + m.dxcId +
				                            ", Tools/dxc is " + dxcId + ". Run cook-shaders.py --store";
				if (CVars::ShadersCookedStrict.Get())
					SS_CORE_ERROR("{}", message);
				else
					SS_CORE_WARN("{}", message);
				return false;
			}();
			return s_Matches;
		}

		// Produces the .spv for one stage file (a plain single-`main` HLSL file): cooked store, then user
		// cache, then dxc. Without the source file only the cooked store can answer. Returns false on failure.
		bool CompileStageFileToSpirvCache(const std::string& sourcePath, const std::string_view stage,
		                                  const ShaderDefines& defines, const bool debug, std::string& outSpv)
		{
			// Shader load paths are engine-relative (e.g. "Engine/Shaders/Foo.hlsl"). Resolve against the
			// engine root (exe-relative) so a moved/packaged exe still finds them; an absolute path (rare)
			// passes through unchanged. A game's shaders live in its own project. See ResolveShaderSource.
			const fs::path srcPath = ResolveShaderSource(sourcePath);
			std::error_code ec;
			const bool hasSource = fs::exists(srcPath, ec);
			const std::string fullText = hasSource ? ReadShaderText(srcPath) : std::string{};
			if (hasSource && fullText.empty())
			{
				SS_CORE_ERROR("Shader source is empty: {}", sourcePath);
				return false;
			}

			// Defines and the opt level key the cache so variants never collide on one .spv.
			// render.shaders.opt is ReadOnly, so every call in a run sees one level.
			const ShaderStageRecipe recipe = RecipeFor(stage);
			const int optLevel = CVars::ShadersOpt.Get();
			std::optional<uint64_t> key;
			if (hasSource)
			{
				const uint64_t headers = HashShaderHeaders(GetEngineRoot() / "Engine" / "Shaders" / "Include");
				key = ComputeShaderKey(fullText, headers, recipe.flagsTag, defines, debug, optLevel);
			}
			const fs::path outSpvPath = key ? GetShaderCacheDir() / (srcPath.stem().string() + "_" + ShaderKeyToHex(*key) + ".spv") : fs::path{};

			const auto cooked = [&]() -> std::string
			{
				const auto& manifest = GetCookedManifest();
				const std::string name = CookedSourceName(srcPath, GetEngineRoot(), sourcePath);
				if (manifest && key && !CookedByCurrentDxc(*manifest))
					return {}; // reported once for the whole store, not per stage
				std::string blob;
				if (manifest)
					blob = FindCookedBlob(*manifest, GetCookedShaderDir(), name, stage, defines, debug, key).string();
				if (blob.empty() && CVars::ShadersCookedStrict.Get() && IsCookedStoreRequest(name, defines, debug))
					SS_CORE_ERROR("Uncooked shader permutation: {} [{}]", sourcePath, JoinDefines(defines));
				return blob;
			};
			const auto cached = [&]() -> std::string
			{ return key && CachedSpirvIsValid(outSpvPath, *key, false) ? outSpvPath.string() : std::string{}; };
			const auto compile = [&](ShaderOrigin& origin) -> std::string
			{
				if (!key)
				{
					SS_CORE_ERROR("No source and no cooked SPIR-V for shader {} [{}]", sourcePath, JoinDefines(defines));
					return {};
				}
				return CompileIntoUserCache(sourcePath, srcPath, outSpvPath, *key, recipe.profile, defines, debug, optLevel, origin);
			};

			outSpv = ResolveShaderSpirv(cooked, cached, compile, g_ShaderResolveStats);
			return !outSpv.empty();
		}

	}

	// NOTE: the constructors deliberately do NOT compile. Compilation spawns dxc.exe (seconds on a cold
	// cache) and is kicked onto a JobSystem worker by ShaderLibrary::Load right after construction, so the
	// object exists immediately in a not-ready state and the main thread never blocks. Compile() is called
	// on the worker (and synchronously by Recompile() for hot-reload).
	VulkanShader::VulkanShader(std::string filepath, ShaderDefines features)
	    : m_Filepath(std::move(filepath)), m_FeatureDefines(std::move(features))
	{
		m_VertPath = m_Filepath; // single-path == a compute shader
	}

	VulkanShader::VulkanShader(std::string vertPath, std::string fragPath, ShaderDefines features)
	    : m_Filepath(vertPath + "|" + fragPath) // composite label for logging / library keying
	      ,
	      m_VertPath(std::move(vertPath)), m_FragPath(std::move(fragPath)), m_FeatureDefines(std::move(features))
	{
	}

	std::string VulkanShader::GetCompiledPath(const ShaderStageKind stage) const
	{
		// Empty until Compile() finishes (m_Ready). Callers gate on IsReady()/non-empty before building a
		// pipeline; returning empty here is the "not ready yet" signal, not an error.
		std::lock_guard lock(m_Mutex);
		switch (stage)
		{
		case ShaderStageKind::Vertex:
			return m_Compiled.Vert;
		case ShaderStageKind::Fragment:
			return m_Compiled.Frag;
		case ShaderStageKind::Compute:
			return m_Compiled.Comp;
		}
		return {};
	}

	void VulkanShader::Compile()
	{
		// Runs on a JobSystem worker (or synchronously via Recompile). The slow dxc.exe work happens OUTSIDE
		// the lock; only the short result-publish is locked, then m_Ready is released so a main-thread reader
		// sees a fully-populated result or nothing. m_VertPath/m_FragPath are immutable post-construction, so
		// reading them here is race-free.

		// Build this compile's variant define list from the shader's permutation intent. THIS is the single
		// place a new permutation axis is added (one push_back) — the compile chain + cache key are generic
		// over the list, so nothing downstream changes. Read once here so both stages + the cache key agree.
		ShaderDefines defines = m_FeatureDefines; // call-site permutation, then dynamic, then capability axes
		{
			std::lock_guard lock(m_DefinesMutex);
			defines.insert(defines.end(), m_DynamicDefines.begin(), m_DynamicDefines.end());
		}
		// RT axis (#118): emit SS_RAYTRACING only when the device supports RT AND the selector isn't
		// ForceNonRT. A non-RT device never emits RT regardless (effects are force-off there anyway).
		if (Renderer::IsRayTracingSupported() &&
		    m_Permutation.load(std::memory_order_relaxed) != ShaderPermutation::ForceNonRT)
		{
			defines.emplace_back("SS_RAYTRACING=1");
		}

		// fp16 capability axis (# fp16 inference): emit SS_FP16 when the device supports fp16 shader math +
		// 16-bit storage. Only NeuralConv.comp wraps its Weights buffer in #ifdef SS_FP16; every other shader
		// ignores the define (no #ifdef), so this is a no-op for them but keeps the .spv cache key correct
		// (an fp16-capable machine caches distinct SPIR-V). A non-fp16 device never emits it -> the fp32 path.
		if (Renderer::IsFloat16Supported()) // already folds in the render.fp16 CVar
		{
			defines.emplace_back("SS_FP16=1");
		}

		// Shader optimization mode (render.shaders.debug, Unreal r.Shaders.Optimize model). Read once here so
		// both stages of a graphics shader + the cache key agree. NOT a define (that list also feeds -D args);
		// it's a separate compile flag that keys the cache on its own.
		const bool debug = CVars::ShadersDebug.Get();

		// Two-path graphics: separate vertex + fragment files, each a plain single-`main` HLSL file
		// compiled directly (no #type split). The preferred form.
		if (!m_FragPath.empty())
		{
			std::string vert, frag;
			// SM 6.5 (was 6.0): the fragment stage may use inline ray query for RT sun shadows (#118); it's a
			// strict superset so vertex/fragment shaders that don't use it compile identically.
			if (!CompileStageFileToSpirvCache(m_VertPath, "vert", defines, debug, vert) ||
			    !CompileStageFileToSpirvCache(m_FragPath, "frag", defines, debug, frag))
			{
				SS_CORE_ERROR("VulkanShader: failed to compile graphics shader {}", m_Filepath);
				return; // leaves m_Ready false: the pipeline never builds, rather than building from garbage
			}
			{
				std::lock_guard lock(m_Mutex);
				m_Compiled.Vert = std::move(vert);
				m_Compiled.Frag = std::move(frag);
				++m_Compiled.Version;
			}
			m_Ready.store(true, std::memory_order_release);
			return;
		}

		// Single-path: a compute shader. Since graphics shaders are now two-path (separate vert+frag
		// files), a single-path shader is unambiguously compute — compile the file directly as cs_6_5.
		// SM 6.5 (was 6.0) is required for inline ray query (RayQuery/TraceRayInline, #118) and is a strict
		// superset, so every existing compute shader still compiles unchanged.
		const fs::path p(m_VertPath);
		if (p.extension() != ".hlsl")
		{
			SS_CORE_ERROR("VulkanShader: runtime compile expects .hlsl, got {}", m_VertPath);
			return;
		}

		std::string comp;
		if (!CompileStageFileToSpirvCache(m_VertPath, "comp", defines, debug, comp))
		{
			SS_CORE_ERROR("VulkanShader: failed to compile compute shader {}", m_VertPath);
			return;
		}
		{
			std::lock_guard lock(m_Mutex);
			m_Compiled.Comp = std::move(comp);
			++m_Compiled.Version;
		}
		m_Ready.store(true, std::memory_order_release);
	}
}
