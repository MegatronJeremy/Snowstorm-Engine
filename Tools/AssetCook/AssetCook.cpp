// CPU-only asset cook front end: needs no device and no active Project.
//
//   AssetCook --list --project <file.ssproj> [--scene <path>]...
//
// --list prints the reference closure of the scenes (default: the project's StartScene). A relative --scene
// resolves against the project directory, like StartScene.
// Exit 0: listed. Exit 1: the project or registry did not load, or something is unresolved. Exit 2: usage.

#include "Snowstorm/Assets/ReferenceClosure.hpp"
#include "Snowstorm/Core/Log.hpp"
#include "Snowstorm/Project/ProjectSerializer.hpp"

#include <exception>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace Snowstorm;

namespace
{
	struct Options
	{
		bool List = false;
		fs::path Project;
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
		if (!o.List || o.Project.empty())
		{
			std::cerr << "usage: AssetCook --list --project <file.ssproj> [--scene <path>]...\n";
			return std::nullopt;
		}
		return o;
	}

	int ListClosure(const Options& options)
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

		std::cout << FormatClosureReport(closure, registry);
		return closure.Unresolved.empty() ? 0 : 1;
	}
}

int main(const int argc, char** argv)
{
	Log::Init();

	const std::optional<Options> options = ParseArgs(argc, argv);
	if (!options)
		return 2;

	try
	{
		return ListClosure(*options);
	}
	catch (const std::exception& e) // a registry that is not JSON throws
	{
		std::cerr << "FAIL: " << e.what() << "\n";
		return 1;
	}
}
