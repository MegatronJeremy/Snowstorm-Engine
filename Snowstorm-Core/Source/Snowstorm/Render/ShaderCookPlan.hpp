#pragma once

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

namespace Snowstorm
{
	// What an offline cook compiles. Header-only and std-only, so Tools/ShaderCook builds without the engine.

	struct ShaderFeature
	{
		std::string tag;
		std::vector<std::string> defines;
		bool storeOnly = false; // cooked for runtime loading, not into the RGA modules
	};

	// Keyed by shader stem, e.g. "GI.comp".
	using ShaderPermutationTable = std::map<std::string, std::vector<ShaderFeature>>;

	// Parses Scripts/shader-permutations.txt: `<shader stem> | <tag> | <defines...> [| store]`, '#' comments.
	[[nodiscard]] inline ShaderPermutationTable LoadShaderPermutations(const std::filesystem::path& file)
	{
		const auto trim = [](const std::string& s)
		{
			const auto b = s.find_first_not_of(" \t\r");
			return b == std::string::npos ? std::string() : s.substr(b, s.find_last_not_of(" \t\r") - b + 1);
		};

		ShaderPermutationTable out;
		std::ifstream in(file);
		std::string line;
		while (std::getline(in, line))
		{
			line = trim(line);
			if (line.empty() || line[0] == '#')
				continue;
			std::vector<std::string> cols;
			std::stringstream ss(line);
			std::string col;
			while (std::getline(ss, col, '|'))
				cols.push_back(trim(col));
			if (cols.size() < 2 || cols[0].empty() || cols[1].empty())
				continue;
			ShaderFeature f{cols[1], {}};
			if (cols.size() > 2)
			{
				std::stringstream ds(cols[2]);
				std::string d;
				while (ds >> d)
					f.defines.push_back(d);
			}
			f.storeOnly = cols.size() > 3 && cols[3] == "store";
			out[cols[0]].push_back(std::move(f));
		}
		return out;
	}

	// The feature sets a run may request for a shader with these table lines. A "store" line adds to the plain
	// request, so the plain one is implied when there is no other line.
	[[nodiscard]] inline std::vector<ShaderFeature> RuntimeShaderFeatures(std::vector<ShaderFeature> listed)
	{
		if (std::all_of(listed.begin(), listed.end(), [](const ShaderFeature& f)
		                { return f.storeOnly; }))
			listed.insert(listed.begin(), ShaderFeature{});
		return listed;
	}

	struct ShaderCookJob
	{
		std::filesystem::path source;
		std::vector<std::string> defines; // feature defines, then capability defines, as the runtime orders them

		bool operator<(const ShaderCookJob& o) const { return std::tie(source, defines) < std::tie(o.source, o.defines); }
	};

	// Every compile a run may request: each source, times its feature permutations, times each device
	// capability combination (the target device is unknown at cook time, and the lit shader drops
	// SS_RAYTRACING on an RT device when no RT effect is on).
	//
	// A material program compiles both stages with one define list, so `materialVertex` also takes the
	// permutations of every shader in `materialFragments`. Sorted and unique.
	[[nodiscard]] inline std::vector<ShaderCookJob> PlanShaderCook(const std::vector<std::filesystem::path>& sources,
	                                                               const std::filesystem::path& materialVertex,
	                                                               const std::vector<std::filesystem::path>& materialFragments,
	                                                               const ShaderPermutationTable& table)
	{
		const std::vector<std::vector<std::string>> capabilities{
		    {}, {"SS_RAYTRACING=1"}, {"SS_FP16=1"}, {"SS_RAYTRACING=1", "SS_FP16=1"}};

		std::set<ShaderCookJob> jobs;
		const auto add = [&](const std::filesystem::path& source, const std::filesystem::path& featuresOf)
		{
			const auto it = table.find(featuresOf.stem().string());
			const std::vector<ShaderFeature> features =
			    RuntimeShaderFeatures(it == table.end() ? std::vector<ShaderFeature>{} : it->second);
			for (const ShaderFeature& f : features)
			{
				for (const auto& capability : capabilities)
				{
					ShaderCookJob job{source, f.defines};
					job.defines.insert(job.defines.end(), capability.begin(), capability.end());
					jobs.insert(std::move(job));
				}
			}
		};

		for (const auto& source : sources)
			add(source, source);
		for (const auto& fragment : materialFragments)
		{
			add(fragment, fragment);
			add(materialVertex, fragment);
		}
		return {jobs.begin(), jobs.end()};
	}
}
