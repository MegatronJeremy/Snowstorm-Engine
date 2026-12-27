#pragma once

#include <atomic>
#include <unordered_map>
#include <unordered_set>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

#include "Snowstorm/Assets/UnreferencedEviction.hpp"
#include "Snowstorm/Core/Base.hpp"
#include "Snowstorm/Render/CompileGate.hpp"
#include "Snowstorm/Service/Service.hpp"

namespace Snowstorm
{
	enum class ShaderStageKind : uint8_t
	{
		Vertex = 0,
		Fragment = 1,
		Compute = 2
	};

	// A shader-variant define set: each entry is a preprocessor macro, `"NAME"` or `"NAME=value"`, passed to
	// the compiler as `-D <entry>` and folded (in order) into the .spv cache key so each variant caches
	// separately. This is the generic permutation mechanism (cf. Unity multi_compile keywords / Unreal
	// FShaderPermutationVector): the compile chain takes one define LIST, not one bool per feature, so a new
	// permutation axis is a `push_back` where the list is built — it never widens a function signature.
	using ShaderDefines = std::vector<std::string>;

	// Ray-tracing shader permutation selector (#118 perf). A shader wrapping its TLAS/RayQuery code in
	// `#ifdef SS_RAYTRACING` can be compiled as the cheap NON-RT variant or the heavy RT variant.
	//   Auto       = follow device capability (RT variant on an RT GPU) — the original behavior; the right
	//                default for a shader that ALWAYS needs RT when the device has it (e.g. Pick).
	//   ForceNonRT = never emit the RT variant, even on an RT GPU. DefaultLit uses this when no RT effect is
	//                enabled, so a scene with RT off doesn't pay the RT permutation's occupancy tax.
	// A non-RT device compiles the non-RT variant either way (the effects are force-off there). Changing a
	// shader's permutation then Recompile()-ing swaps the SPIR-V (version bumps -> pipelines rebuild).
	enum class ShaderPermutation : uint8_t
	{
		Auto = 0,
		ForceNonRT = 1
	};

	class Shader
	{
	public:
		Shader() = default;
		virtual ~Shader() = default;

		Shader(const Shader& other) = delete;
		Shader(Shader&& other) = delete;
		Shader& operator=(const Shader& other) = delete;
		Shader& operator=(Shader&& other) = delete;

		// Asset identity (source path)
		[[nodiscard]] virtual const std::string& GetPath() const = 0;

		// Optional: return original source path
		[[nodiscard]] virtual std::string GetShaderPath() = 0;

		// Compiled artifact path in cache folder (e.g. Engine/cache/shaders/X_<hash>.vert.spv)
		[[nodiscard]] virtual std::string GetCompiledPath(ShaderStageKind stage) const = 0;

		// True once compilation has finished and the SPIR-V artifact paths are available. Compilation runs
		// asynchronously on a JobSystem worker (see ShaderLibrary::Load), so a freshly-loaded shader is NOT
		// ready immediately on a cold cache; pipeline creation must poll this rather than assume readiness.
		[[nodiscard]] virtual bool IsReady() const = 0;

		// Changes whenever recompilation produced new artifacts
		[[nodiscard]] virtual uint64_t GetVersion() const = 0;

		// One published compile result. Paths and version are read in a single call, so a pipeline stamps
		// the version of the exact SPIR-V it built from even if a worker publishes concurrently.
		struct CompiledShader
		{
			uint64_t Version = 0;
			std::string Vert;
			std::string Frag;
			std::string Comp;
		};
		[[nodiscard]] virtual CompiledShader GetCompiled() const = 0;

		// RT permutation selector (#118 perf). Default Auto = device-gated (original behavior). Set to
		// ForceNonRT + Recompile() to swap to the cheap non-RT SPIR-V (e.g. DefaultLit when no RT effect is
		// on). Read at Compile() time; the choice keys the .spv cache so variants don't collide.
		[[nodiscard]] virtual ShaderPermutation GetPermutation() const = 0;
		virtual void SetPermutation(ShaderPermutation p) = 0;

		// DYNAMIC permutation defines: additive axes whose value is a frame-constant global rather than a
		// property of the call site, so exactly ONE variant is ever live and swapping it should replace this
		// shader's SPIR-V in place. That is why these mutate rather than key the library: materials hold a
		// Ref<Pipeline>, and Pipeline::Reload swaps the module under them, where a new library entry would
		// force every material to re-resolve. Contrast the immutable call-site set passed to Load(), which
		// exists for variants that must coexist. Set then Recompile(); the choice keys the .spv cache.
		[[nodiscard]] virtual ShaderDefines GetDynamicDefines() const = 0;
		virtual void SetDynamicDefines(ShaderDefines defines) = 0;

		// Overlapping calls coalesce (CompileGate): a call made while a compile runs returns at once and the
		// running chain compiles again from the latest inputs, so the last request is always what gets published.
		void Recompile()
		{
			if (!m_Gate.Request())
				return;
			do
			{
				Compile();
			} while (m_Gate.Finish());
		}

		// Single-path: a compute shader (one file).
		static Ref<Shader> Create(const std::string& filepath, ShaderDefines features = {});
		// Two-path graphics: separate vertex + fragment files (each a plain single-`main` HLSL file).
		static Ref<Shader> Create(const std::string& vertPath, const std::string& fragPath, ShaderDefines features = {});

		// True from the moment a library job is queued for this shader until its Recompile() returns, so a
		// queued job that has not yet reached the gate still reads as in flight.
		[[nodiscard]] bool IsCompiling() const { return m_Queued.load(std::memory_order_acquire) > 0; }
		void NoteCompileQueued() { m_Queued.fetch_add(1, std::memory_order_acq_rel); }
		void NoteCompileDone() { m_Queued.fetch_sub(1, std::memory_order_acq_rel); }

	protected:
		virtual void Compile() = 0;

	private:
		CompileGate m_Gate;
		std::atomic<uint32_t> m_Queued{0};
	};

	// Application-scoped shader cache: owns compiled shaders keyed by source path and drives hot-reload
	// (ReloadAll re-checks mtimes). Device-lifetime, shared across every World (see RegisterCoreServices).
	class ShaderLibrary final : public Service
	{
	public:
		// Logs how many stages the cooked store, the user cache and dxc each answered.
		~ShaderLibrary() override;

		// `features` are the CALL SITE's permutation defines, distinct from the device-capability axes
		// (SS_RAYTRACING / SS_FP16) the backend folds in on top. They are part of the library key, so two
		// consumers of one file can hold different variants at the same time, and each set is immutable for
		// the life of its Shader. That is the difference from SetPermutation, which mutates the single
		// instance every consumer shares. Empty (the default) keys on the bare path, leaving existing call
		// sites untouched. Cf. Unreal keying its shader map by (type, permutation id).
		Ref<Shader> Load(const std::string& filepath, ShaderDefines features = {});
		// Two-path graphics load, keyed on "vert|frag" so vert/frag are hot-reloaded together.
		Ref<Shader> Load(const std::string& vertPath, const std::string& fragPath, ShaderDefines features = {});
		Ref<Shader> Get(const std::string& filepath);

		// The library key for a shader, exposed because it is NOT just the path any more: each source is
		// canonicalised to its virtual path first, so the same file reached by a relative path (every
		// render pass) and by an absolute one (AssetManagerSingleton::GetShader) is one entry rather than
		// two. Anything that looks a shader up without going through Load must build its key with this,
		// or it silently misses.
		[[nodiscard]] static std::string MakeKey(const std::string& vertPath, const std::string& fragPath,
		                                         const ShaderDefines& features = {});
		[[nodiscard]] static std::string MakeKey(const std::string& filepath,
		                                         const ShaderDefines& features = {});

		[[nodiscard]] bool Exists(const std::string& filepath) const;

		void ReloadAll();

		// Queues a recompile on a JobSystem worker; the shader keeps its previous SPIR-V until the new one is
		// published, and keeps it if the compile fails. Poll Shader::IsCompiling()/GetVersion() for the outcome.
		void RequestRecompile(const Ref<Shader>& shader) { SubmitAsyncCompile(shader); }

		// Scene-transition sweep (#77): drops every shader no pipeline, cache or in-flight compile still
		// references, releasing it after `retireDelay` Advance() calls. Main thread only.
		// `cacheHeld`: shaders AssetManagerSingleton's handle cache also holds one reference to.
		size_t EvictUnreferenced(uint32_t retireDelay, const std::unordered_set<const Shader*>& cacheHeld,
		                         std::vector<const Shader*>& evicted);
		void Advance() { m_Retired.Advance(); }
		[[nodiscard]] size_t RetiringCount() const { return m_Retired.Size(); }

		// Async-compile progress for a loading bar (same idiom as AssetManagerSingleton's
		// PendingLoadCount/Total). PendingCompileCount = shaders still compiling right now; PendingCompileTotal
		// = high-water mark since the queue was last empty, so a bar reads "compiled = total - pending".
		[[nodiscard]] uint32_t PendingCompileCount() const { return m_PendingCompiles.load(std::memory_order_relaxed); }
		[[nodiscard]] uint32_t PendingCompileTotal() const { return m_PendingCompileTotal; }

	private:
		void Add(const Ref<Shader>& shader, const std::string& filepath);

		// Kick a shader's compile onto a JobSystem worker (falls back to synchronous if no JobSystem), and
		// track it for the progress counters. Shared by both Load overloads.
		void SubmitAsyncCompile(const Ref<Shader>& shader);

		std::unordered_map<std::string, Ref<Shader>> m_Shaders;
		RetireQueue<Ref<Shader>> m_Retired;
		std::unordered_map<std::string, std::filesystem::file_time_type> m_LastModifications;

		// In-flight async compiles. Incremented on submit, decremented by the worker when done. Atomic
		// because workers touch the count off the main thread; the total resets to 0 when the count hits 0.
		std::atomic<uint32_t> m_PendingCompiles{0};
		uint32_t m_PendingCompileTotal = 0;
	};
}
