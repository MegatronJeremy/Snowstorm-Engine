// CPU-only asset cook front end: needs no device and no active Project.
//
//   AssetCook --list --project <file.ssproj> [--scene <path>]...
//   AssetCook --out <cacheRoot> --project <file.ssproj> [--scene <path>]... [--from <cacheRoot> | --require-warm]
//
// --engine-root <dir> reads Engine/Shaders and Tools/dxc from another tree (the stage). --permutations <file>
// names the permutation table, by default <engine root>/Scripts/shader-permutations.txt.
// --from names another cache root, laid out the same (the development cache): an artifact of the plan that
// --out lacks and that one holds is copied instead of cooked. Nothing outside the plan is copied.
// --require-warm fails when any stage had to run dxc, which proves a previous cook covers the plan. It is
// refused with --from, where a copy would hide the miss it looks for.
// --list prints the reference closure of the scenes (default: the project's StartScene). A relative --scene
// resolves against the project directory, like StartScene.
// --out cooks into <cacheRoot>, laid out like Engine/cache: every engine shader (CVars, not scenes, decide which
// passes run) and the closure's material shaders with their permutations, then the closure's meshes (geometry
// and bounds) and texture variants, named as a run names them. IBL is not cooked. The project's settings,
// SnowstormStartup.cfg and SS_* environment variables apply, so the texture cook matches a run's.
// --require-warm also fails when any mesh or texture was not already in <cacheRoot>.
// Exit 0: done. Exit 1: the project or registry did not load, something is unresolved, a shader, mesh or texture
// did not cook, or --require-warm found one that was not in the cache.
// Exit 2: usage.

#include "Snowstorm/Assets/DerivedData.hpp"
#include "Snowstorm/Assets/MeshBoundsBuilder.hpp"
#include "Snowstorm/Assets/MeshCache.hpp"
#include "Snowstorm/Assets/MeshMetaCache.hpp"
#include "Snowstorm/Assets/MeshSourceHash.hpp"
#include "Snowstorm/Assets/ReferenceClosure.hpp"
#include "Snowstorm/Assets/SourceHashIndex.hpp"
#include "Snowstorm/Assets/TextureCache.hpp"
#include "Snowstorm/Assets/VirtualPath.hpp"
#include "Snowstorm/Core/EngineCVars.hpp"
#include "Snowstorm/Core/Log.hpp"
#include "Snowstorm/Project/ProjectSerializer.hpp"
#include "Snowstorm/Render/MeshLibrary.hpp"
#include "Snowstorm/Render/ShaderCache.hpp"
#include "Snowstorm/Render/ShaderCookPlan.hpp"
#include "Snowstorm/Render/ShaderResolve.hpp"
#include "Snowstorm/Render/Texture.hpp"
#include "Snowstorm/Render/TextureCook.hpp"
#include "Snowstorm/Utility/EnginePaths.hpp"

#include <algorithm>
#include <atomic>
#include <exception>
#include <filesystem>
#include <functional>
#include <iostream>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace Snowstorm;

namespace
{
	struct Options
	{
		bool List = false;
		bool RequireWarm = false;
		fs::path Project;
		fs::path Out;
		fs::path From;
		fs::path EngineRoot;
		fs::path Permutations;
		std::vector<fs::path> Scenes;
	};

	std::optional<Options> ParseArgs(const int argc, char** argv)
	{
		Options o;
		for (int i = 1; i < argc; ++i)
		{
			const std::string a = argv[i];
			const bool hasValue = i + 1 < argc;
			if (a == "--list")
				o.List = true;
			else if (a == "--require-warm")
				o.RequireWarm = true;
			else if (a == "--engine-root" && hasValue)
				o.EngineRoot = argv[++i];
			else if (a == "--permutations" && hasValue)
				o.Permutations = argv[++i];
			else if (a == "--out" && hasValue)
				o.Out = argv[++i];
			else if (a == "--from" && hasValue)
				o.From = argv[++i];
			else if (a == "--project" && hasValue)
				o.Project = argv[++i];
			else if (a == "--scene" && hasValue)
				o.Scenes.emplace_back(argv[++i]);
			else
			{
				std::cerr << "FAIL: unknown or incomplete argument '" << a << "'\n";
				return std::nullopt;
			}
		}
		if (o.List != o.Out.empty() || o.Project.empty() || (!o.From.empty() && (o.List || o.RequireWarm)))
		{
			std::cerr << "usage: AssetCook (--list | --out <cacheRoot> [--from <cacheRoot> | --require-warm])\n"
			             "                 --project <file.ssproj> [--scene <path>]...\n"
			             "                 [--engine-root <dir>] [--permutations <file>]\n";
			return std::nullopt;
		}
		return o;
	}

	// An engine file has one spelling whether a material or the registry names it or a directory scan finds it.
	fs::path ResolveContentPath(const fs::path& assetDir, const std::string& path)
	{
		constexpr std::string_view kEngine = "/Engine/";
		if (path.starts_with(kEngine))
			return GetEngineRoot() / "Engine" / path.substr(kEngine.size());
		if (path.starts_with("Engine/"))
			return GetEngineRoot() / path;
		return ResolveProjectAssetPath(assetDir, path);
	}

	// Runs work(0..count-1) on every core. An exception fails its item instead of terminating the process.
	size_t ParallelCountFailures(const size_t count, const std::function<bool(size_t)>& work)
	{
		std::atomic<size_t> next = 0;
		std::atomic<size_t> failed = 0;
		const auto run = [&]
		{
			for (size_t i = next++; i < count; i = next++)
			{
				try
				{
					if (!work(i))
						++failed;
				}
				catch (const std::exception& e)
				{
					SS_CORE_ERROR("Cook item {} of {}: {}", i, count, e.what());
					++failed;
				}
			}
		};

		std::vector<std::thread> workers;
		for (unsigned i = 1; i < std::max(1u, std::thread::hardware_concurrency()); ++i)
			workers.emplace_back(run);
		run();
		for (std::thread& worker : workers)
			worker.join();
		return failed;
	}

	// One line per artifact kind. `cooked` counts what was not in the cache before.
	bool ReportAssets(const char* kind, const size_t total, const size_t failed, const size_t cooked, const Options& options)
	{
		std::cout << kind << " " << total - failed << " ok, " << failed << " failed, " << cooked << " cooked -> "
		          << options.Out.string() << "\n";
		if (options.RequireWarm && cooked != 0)
		{
			std::cerr << "FAIL: --require-warm, but " << cooked << " " << kind << " were not in the cache\n";
			return false;
		}
		return failed == 0;
	}

	// The geometry blob and bounds of one mesh registry row. A whole-file mesh has no geometry blob: a run
	// parses its source every time.
	bool CookMesh(MeshLibrary& library, const fs::path& file, const int submesh, const fs::path& from, bool& cooked)
	{
		const uint64_t sourceHash = MeshSourceHash(file);
		if (sourceHash == 0)
			return false;

		const fs::path bounds = MeshMetaCacheIO::GetCachePath(sourceHash, submesh);
		TakeDerivedData(from, bounds);
		cooked = !fs::exists(bounds);
		MeshBounds computed{};
		if (submesh < 0)
		{
			if (cooked && ComputeMeshBoundsAssimp(file, computed))
				(void)MeshMetaCacheIO::Save(file, submesh, computed);
			return fs::exists(bounds);
		}

		const fs::path geometry = MeshCacheIO::GetCachePath(sourceHash, submesh);
		TakeDerivedData(from, geometry);
		cooked = cooked || !fs::exists(geometry);
		const std::optional<CookedMesh> mesh = library.LoadCookedCPU(file.string(), submesh);
		if (mesh && !fs::exists(bounds) && ComputeMeshBoundsFromVertices(mesh->Vertices, computed))
			(void)MeshMetaCacheIO::Save(file, submesh, computed);
		return mesh && fs::exists(geometry) && fs::exists(bounds);
	}

	bool CookMeshes(const Project& project, const ReferenceClosure& closure, const AssetRegistry& registry, const Options& options)
	{
		// One thread: the submeshes of a file share one parse, which is most of the work.
		MeshLibrary library;
		size_t failed = 0;
		size_t cooked = 0;
		for (const uint64_t handle : closure.Meshes)
		{
			const AssetMetadata* meta = registry.GetMetadata(AssetHandle(handle));
			const VirtualPath::AssetRef ref = VirtualPath::SplitSubResource(meta->Path.string());
			bool wasCold = false;
			if (!CookMesh(library, ResolveContentPath(project.GetAssetDirectory(), ref.Path), ref.SubResource, options.From, wasCold))
			{
				std::cerr << "FAIL: mesh not cooked: " << meta->Path.string() << "\n";
				++failed;
			}
			else if (wasCold)
				++cooked;
		}
		return ReportAssets("meshes", closure.Meshes.size(), failed, cooked, options);
	}

	bool CookTextures(const Project& project, const ReferenceClosure& closure, const AssetRegistry& registry, const Options& options)
	{
		const std::set<TextureVariantCook> planned =
		    PlanTextureVariants(closure, registry, ProjectMaterialLoader(project.GetAssetDirectory()));
		const std::vector<TextureVariantCook> variants(planned.begin(), planned.end());

		std::atomic<size_t> cooked = 0;
		const size_t failed = ParallelCountFailures(variants.size(), [&](const size_t i)
		                                            {
			const TextureVariantCook& variant = variants[i];
			const AssetMetadata* meta = registry.GetMetadata(AssetHandle(variant.Texture));
			const fs::path file = ResolveContentPath(project.GetAssetDirectory(), meta->Path.generic_string());
			const uint64_t sourceHash = SourceHashIndex::Get().Hash(file);
			const TextureCookPlan plan = PlanTextureCook(variant.Role, variant.Srgb, CVars::CompressTextures.Get(),
			                                             CVars::TextureQuality.Get());
			const fs::path blob = TextureCacheIO::GetCachePath(sourceHash, plan.Key);
			TakeDerivedData(options.From, blob);
			const bool wasCold = !fs::exists(blob);
			if (sourceHash == 0 || !Texture::DecodeCPU(file, variant.Role, variant.Srgb) || !fs::exists(blob))
			{
				SS_CORE_ERROR("Texture not cooked: {}", meta->Path.string());
				return false;
			}
			if (wasCold)
				++cooked;
			return true; });
		return ReportAssets("textures", variants.size(), failed, cooked, options);
	}

	int CookShaders(const Project& project, const ReferenceClosure& closure, const Options& options)
	{
		const fs::path shaderDir = GetEngineRoot() / "Engine" / "Shaders";
		const fs::path tableFile = options.Permutations.empty() ? GetEngineRoot() / "Scripts" / "shader-permutations.txt"
		                                                        : options.Permutations;
		const ShaderPermutationTable table = LoadShaderPermutations(tableFile);
		if (table.empty())
		{
			std::cerr << "FAIL: no shader permutations in " << tableFile << "\n";
			return 1;
		}

		std::vector<fs::path> sources;
		for (const auto& entry : fs::directory_iterator(shaderDir))
			if (entry.is_regular_file() && entry.path().extension() == ".hlsl")
				sources.push_back(entry.path());

		std::vector<fs::path> materialShaders;
		for (const std::string& shader : closure.Shaders)
		{
			const fs::path file = ResolveContentPath(project.GetAssetDirectory(), shader);
			if (!fs::is_regular_file(file))
			{
				std::cerr << "FAIL: material shader not found: " << shader << "\n";
				return 1;
			}
			materialShaders.push_back(file);
		}

		const std::vector<ShaderCookJob> jobs = PlanShaderCook(sources, shaderDir / "Mesh.vert.hlsl", materialShaders, table);
		const fs::path cacheDir = options.Out / "shaders";
		const fs::path sharedDir = options.From.empty() ? fs::path{} : options.From / "shaders";

		const size_t failed = ParallelCountFailures(jobs.size(), [&](const size_t i)
		                                            {
			const ShaderCookJob& job = jobs[i];
			std::string spv;
			// The optimized, non-debug build is what a run asks for by default.
			return CompileStageFileToSpirvCache(cacheDir, job.source.string(), ShaderStageName(job.source), job.defines,
			                                    false, kShaderOptDefault, spv, sharedDir); });

		const uint32_t compiled = g_ShaderResolveStats.dxcCompiles.load();
		std::cout << "shader stages " << jobs.size() - failed << " ok, " << failed << " failed, " << compiled
		          << " compiled by dxc -> " << cacheDir.string() << "\n";
		if (options.RequireWarm && compiled != 0)
		{
			std::cerr << "FAIL: --require-warm, but " << compiled << " stages were not in the cache\n";
			return 1;
		}
		return failed == 0 ? 0 : 1;
	}

	int Run(const Options& options)
	{
		Project project;
		if (!ProjectSerializer::Deserialize(project, options.Project))
		{
			std::cerr << "FAIL: cannot load project " << options.Project << "\n";
			return 1;
		}

		std::vector<fs::path> scenes;
		for (const fs::path& scene : options.Scenes)
			scenes.push_back(project.GetProjectDirectory() / scene);
		if (scenes.empty())
			scenes.push_back(project.GetStartScenePath());

		ReferenceClosure closure;
		AssetRegistry registry;
		if (!ComputeProjectClosure(project.GetAssetDirectory(), project.GetAssetRegistryPath(), scenes, closure) ||
		    !registry.LoadFromFile(project.GetAssetRegistryPath()))
		{
			std::cerr << "FAIL: cannot load registry " << project.GetAssetRegistryPath() << "\n";
			return 1;
		}

		if (options.List || !closure.Unresolved.empty())
		{
			std::cout << FormatClosureReport(closure, registry);
			return closure.Unresolved.empty() ? 0 : 1;
		}
		// The settings a run of this project reads decide how its textures cook.
		CVarRegistry::Get().LoadProjectSettings(project.GetProjectDirectory());

		const int shaders = CookShaders(project, closure, options);
		const bool meshes = CookMeshes(project, closure, registry, options);
		const bool textures = CookTextures(project, closure, registry, options);
		// SourceHashIndex is not saved: --out is what a package ships, and the index is keyed by this machine's paths.
		return shaders == 0 && meshes && textures ? 0 : 1;
	}
}

int main(const int argc, char** argv)
{
	Log::Init();

	std::optional<Options> options = ParseArgs(argc, argv);
	if (!options)
		return 2;

	// Environment and SnowstormStartup.cfg only: the arguments above are the tool's own, not CVars.
	CVarRegistry::Get().Initialize(1, argv);

	// Before the first GetEngineRoot(), which keeps its first answer.
	if (!options->EngineRoot.empty())
		CVars::EngineRoot.Set(options->EngineRoot.string());

	if (!options->Out.empty())
	{
		options->Out = fs::absolute(options->Out);
		SetDerivedDataRoot(options->Out);
		if (!options->From.empty())
			options->From = fs::absolute(options->From);
	}

	try
	{
		return Run(*options);
	}
	catch (const std::exception& e) // a registry that is not JSON throws
	{
		std::cerr << "FAIL: " << e.what() << "\n";
		return 1;
	}
}
