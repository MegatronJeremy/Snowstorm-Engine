#include <catch2/catch_test_macros.hpp>

#include "Snowstorm/Render/ShaderCompile.hpp"
#include "Snowstorm/Render/ShaderCookPlan.hpp"

#include <algorithm>

using namespace Snowstorm;

namespace
{
	bool Has(const std::vector<ShaderCookJob>& jobs, const char* source, const std::vector<std::string>& defines)
	{
		return std::ranges::any_of(jobs, [&](const ShaderCookJob& j)
		                           { return j.source == source && j.defines == defines; });
	}

	const ShaderPermutationTable kTable{{"Lit.frag", {{"shadow", {"SS_SHADOW=1"}}, {"plain", {}}}}};
}

TEST_CASE("ShaderCookPlan: features cross every capability, feature defines first", "[shader]")
{
	const auto jobs = PlanShaderCook({"Lit.frag.hlsl"}, "Mesh.vert.hlsl", {}, kTable);
	REQUIRE(jobs.size() == 8);
	REQUIRE(Has(jobs, "Lit.frag.hlsl", {}));
	REQUIRE(Has(jobs, "Lit.frag.hlsl", {"SS_FP16=1"}));
	REQUIRE(Has(jobs, "Lit.frag.hlsl", {"SS_SHADOW=1", "SS_RAYTRACING=1", "SS_FP16=1"}));
}

TEST_CASE("ShaderCookPlan: the material vertex stage takes its fragment's permutations", "[shader]")
{
	const auto jobs = PlanShaderCook({"Lit.frag.hlsl", "Mesh.vert.hlsl"}, "Mesh.vert.hlsl", {"Lit.frag.hlsl"}, kTable);
	REQUIRE(Has(jobs, "Mesh.vert.hlsl", {"SS_SHADOW=1", "SS_RAYTRACING=1"}));
	REQUIRE(jobs.size() == 16); // both stages x 2 features x 4 capabilities, no duplicates
}

TEST_CASE("ShaderCookPlan: a store line adds to the plain request", "[shader]")
{
	const ShaderPermutationTable table{{"Mesh.vert", {{"shadow", {"SS_SHADOW=1"}, true}}}};
	const auto jobs = PlanShaderCook({"Mesh.vert.hlsl"}, "Mesh.vert.hlsl", {}, table);
	REQUIRE(jobs.size() == 8);
	REQUIRE(Has(jobs, "Mesh.vert.hlsl", {}));
	REQUIRE(Has(jobs, "Mesh.vert.hlsl", {"SS_SHADOW=1"}));
}

TEST_CASE("ShaderCookPlan: stage follows the file name", "[shader]")
{
	REQUIRE(ShaderStageName("a/Mesh.vert.hlsl") == "vert");
	REQUIRE(ShaderStageName("a/Lit.frag.hlsl") == "frag");
	REQUIRE(ShaderStageName("a/GI.comp.hlsl") == "comp");
	REQUIRE(ShaderStageName("a/IBLBRDFLut.hlsl") == "comp");
}

TEST_CASE("ShaderCookPlan: the committed permutation table parses", "[shader]")
{
	const auto table = LoadShaderPermutations(std::filesystem::path(SS_REPO_ROOT) / "Scripts" / "shader-permutations.txt");
	REQUIRE(table.at("DefaultLit.frag").size() == 2);
	REQUIRE(table.at("Mesh.vert").front().storeOnly);
	REQUIRE(table.at("GI.comp").front().defines == std::vector<std::string>{"SS_GI_RESTIR=1"});
}
