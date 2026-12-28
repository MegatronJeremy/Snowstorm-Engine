// CPU-only asset cook front end: needs no device and no active Project.
//
//   AssetCook --list --project <file.ssproj> [--scene <path>]...
//   AssetCook --out <cacheRoot> --project <file.ssproj> [--scene <path>]... [--require-warm]
//
// --engine-root <dir> reads Engine/Shaders and Tools/dxc from another tree (the stage). --permutations <file>
// names the permutation table, by default <engine root>/Scripts/shader-permutations.txt.
// --require-warm fails when any stage had to run dxc, which proves a previous cook covers the plan.
// --list prints the reference closure of the scenes (default: the project's StartScene). A relative --scene
// resolves against the project directory, like StartScene.
// --out cooks into <cacheRoot>, laid out like Engine/cache. It cooks shaders only: every engine shader (CVars,
// not scenes, decide which passes run) and the closure's material shaders, with their permutations.
// Exit 0: done. Exit 1: the project or registry did not load, something is unresolved, or a compile failed.
// Exit 2: usage.

#include "Snowstorm/Assets/ReferenceClosure.hpp"
#include "Snowstorm/Core/EngineCVars.hpp"
#include "Snowstorm/Core/Log.hpp"
#include "Snowstorm/Project/ProjectSerializer.hpp"
#include "Snowstorm/Render/ShaderCache.hpp"
#include "Snowstorm/Render/ShaderCookPlan.hpp"
#include "Snowstorm/Render/ShaderResolve.hpp"
#include "Snowstorm/Utility/EnginePaths.hpp"

#include <algorithm>
#include <atomic>
#include <exception>
#include <filesystem>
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
		if (o.List != o.Out.empty() || o.Project.empty())
		{
			std::cerr << "usage: AssetCook (--list | --out <cacheRoot> [--require-warm]) --project <file.ssproj> [--scene <path>]...\n"
			             "                 [--engine-root <dir>] [--permutations <file>]\n";
			return std::nullopt;
		}
		return o;
	}

	// An engine shader has one spelling whether a material names it or the directory scan finds it.
	fs::path ResolveMaterialShader(const fs::path& assetDir, const std::string& shader)
	{
		constexpr std::string_view kEngine = "/Engine/";
		if (shader.starts_with(kEngine))
			return GetEngineRoot() / "Engine" / shader.substr(kEngine.size());
		if (shader.starts_with("Engine/"))
			return GetEngineRoot() / shader;
		return ResolveProjectAssetPath(assetDir, shader);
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
			const fs::path file = ResolveMaterialShader(project.GetAssetDirectory(), shader);
			if (!fs::is_regular_file(file))
			{
				std::cerr << "FAIL: material shader not found: " << shader << "\n";
				return 1;
			}
			materialShaders.push_back(file);
		}

		const std::vector<ShaderCookJob> jobs = PlanShaderCook(sources, shaderDir / "Mesh.vert.hlsl", materialShaders, table);
		const fs::path cacheDir = options.Out / "shaders";

		std::atomic<size_t> next = 0;
		std::atomic<size_t> failed = 0;
		const auto work = [&]
		{
			for (size_t i = next++; i < jobs.size(); i = next++)
			{
				const ShaderCookJob& job = jobs[i];
				std::string spv;
				try
				{
					// The optimized, non-debug build is what a run asks for by default.
					if (!CompileStageFileToSpirvCache(cacheDir, job.source.string(), ShaderStageName(job.source), job.defines,
					                                  false, kShaderOptDefault, spv))
						++failed;
				}
				catch (const std::exception& e) // an escaping exception would terminate the process
				{
					SS_CORE_ERROR("{}: {}", job.source.string(), e.what());
					++failed;
				}
			}
		};

		std::vector<std::thread> workers;
		for (unsigned i = 1; i < std::max(1u, std::thread::hardware_concurrency()); ++i)
			workers.emplace_back(work);
		work();
		for (std::thread& worker : workers)
			worker.join();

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
		return CookShaders(project, closure, options);
	}
}

int main(const int argc, char** argv)
{
	Log::Init();

	const std::optional<Options> options = ParseArgs(argc, argv);
	if (!options)
		return 2;

	// Before the first GetEngineRoot(), which keeps its first answer.
	if (!options->EngineRoot.empty())
		CVars::EngineRoot.Set(options->EngineRoot.string());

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
