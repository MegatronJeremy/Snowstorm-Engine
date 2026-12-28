#include "VulkanShader.hpp"

#include "Snowstorm/Core/EngineCVars.hpp"
#include "Snowstorm/Core/Log.hpp"
#include "Snowstorm/Render/Renderer.hpp"
#include "Snowstorm/Render/ShaderCache.hpp"
#include "Snowstorm/Utility/EnginePaths.hpp"

#include <filesystem>
#include <mutex>

namespace Snowstorm
{
	namespace fs = std::filesystem;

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
		const int optLevel = CVars::ShadersOpt.Get(); // ReadOnly, so every call in a run sees one level
		const fs::path cacheDir = GetEngineRoot() / "Engine" / "cache" / "shaders";

		// Two-path graphics: separate vertex + fragment files, each a plain single-`main` HLSL file
		// compiled directly (no #type split). The preferred form.
		if (!m_FragPath.empty())
		{
			std::string vert, frag;
			// SM 6.5 (was 6.0): the fragment stage may use inline ray query for RT sun shadows (#118); it's a
			// strict superset so vertex/fragment shaders that don't use it compile identically.
			if (!ResolveStageSpirv(cacheDir, m_VertPath, "vert", defines, debug, optLevel, vert) ||
			    !ResolveStageSpirv(cacheDir, m_FragPath, "frag", defines, debug, optLevel, frag))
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
		if (!ResolveStageSpirv(cacheDir, m_VertPath, "comp", defines, debug, optLevel, comp))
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
