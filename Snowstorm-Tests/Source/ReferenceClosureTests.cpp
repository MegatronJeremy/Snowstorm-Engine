#include <catch2/catch_test_macros.hpp>

#include "Snowstorm/Assets/ReferenceClosure.hpp"

#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>

using namespace Snowstorm;

namespace
{
	struct Fixture
	{
		AssetRegistry Registry;
		std::map<uint64_t, MaterialAsset> Materials;

		AssetHandle Add(const char* path, const AssetType type) { return Registry.Import(path, type); }

		AssetHandle AddMaterial(const char* path, const MaterialAsset& mat)
		{
			const AssetHandle h = Registry.Import(path, AssetType::Material);
			Materials[h.Value()] = mat;
			return h;
		}

		MaterialLoader Loader()
		{
			return [this](const AssetMetadata& meta, MaterialAsset& out)
			{
				const auto it = Materials.find(meta.Handle.Value());
				if (it == Materials.end())
					return false;
				out = it->second;
				return true;
			};
		}

		ReferenceClosure Walk(const nlohmann::json& scene)
		{
			ReferenceClosure closure;
			AddSceneToClosure(scene, Registry, Loader(), closure);
			return closure;
		}
	};

	nlohmann::json Scene(const std::string& componentsJson)
	{
		return nlohmann::json::parse(R"({"Entities":[{"Name":"e","UUID":"42","Components":)" + componentsJson + "}]}");
	}
}

TEST_CASE("The closure follows mesh and material handles into material textures and shader", "[referenceclosure]")
{
	Fixture f;
	const AssetHandle albedo = f.Add("/Game/t/a.png", AssetType::Texture);
	const AssetHandle normal = f.Add("/Game/t/n.png", AssetType::Texture);
	f.Add("/Game/t/unused.png", AssetType::Texture);
	MaterialAsset mat;
	mat.AlbedoTexture = albedo;
	mat.NormalTexture = normal;
	mat.FragmentShader = "/Game/shaders/Custom.frag.hlsl";
	const AssetHandle matH = f.AddMaterial("/Game/m/a.ssmat", mat);
	const AssetHandle mesh = f.Add("/Game/meshes/a.obj", AssetType::Mesh);

	const auto c = f.Walk(Scene(R"({"Snowstorm::MeshComponent":{"$asset":")" + mesh.ToString() +
	                            R"("},"Snowstorm::MaterialComponent":{"$asset":")" + matH.ToString() + R"("}})"));

	CHECK(c.Meshes == std::set<uint64_t>{mesh.Value()});
	CHECK(c.Materials == std::set<uint64_t>{matH.Value()});
	CHECK(c.Textures == std::set<uint64_t>{albedo.Value(), normal.Value()});
	CHECK(c.TextureRoles.at(albedo.Value()) == TextureRole::Albedo);
	CHECK(c.TextureRoles.at(normal.Value()) == TextureRole::Normal);
	CHECK(c.Shaders == std::set<std::string>{"/Game/shaders/Custom.frag.hlsl"});
	CHECK(c.Unresolved.empty());
}

TEST_CASE("Entity ids and unregistered numbers are not assets", "[referenceclosure]")
{
	Fixture f;
	const auto c = f.Walk(Scene(R"({"Snowstorm::Foo":{"Count":"7","Other":"18446744073709551615","Name":"x12"}})"));

	CHECK(c.Meshes.empty());
	CHECK(c.Textures.empty());
	CHECK(c.Unresolved.empty());
}

TEST_CASE("A sprite texture is a closure texture with a sprite variant and no material role", "[referenceclosure]")
{
	Fixture f;
	const AssetHandle tex = f.Add("/Game/t/s.png", AssetType::Texture);
	MaterialAsset mat;
	mat.AlbedoTexture = tex;
	const AssetHandle matH = f.AddMaterial("/Game/m/s.ssmat", mat);

	const auto c = f.Walk(Scene(R"({"Snowstorm::SpriteComponent":{"Texture":")" + tex.ToString() +
	                            R"("},"Snowstorm::MaterialComponent":{"$asset":")" + matH.ToString() + R"("}})"));

	CHECK(c.Textures.contains(tex.Value()));
	CHECK(c.SpriteTextures.contains(tex.Value()));
	CHECK(c.TextureRoles.at(tex.Value()) == TextureRole::Albedo);
}

TEST_CASE("A sprite's emissive map cooks as a sprite texture", "[referenceclosure]")
{
	Fixture f;
	const AssetHandle glow = f.Add("/Game/t/glow.png", AssetType::Texture);

	const auto c = f.Walk(Scene(R"({"Snowstorm::SpriteComponent":{"Emissive":")" + glow.ToString() + R"("}})"));

	CHECK(c.SpriteTextures.contains(glow.Value()));
}

TEST_CASE("Two materials that disagree on a texture's slot leave its role Unknown", "[referenceclosure]")
{
	Fixture f;
	const AssetHandle tex = f.Add("/Game/t/x.png", AssetType::Texture);
	MaterialAsset a;
	a.AlbedoTexture = tex;
	MaterialAsset b;
	b.NormalTexture = tex;
	const AssetHandle ma = f.AddMaterial("/Game/m/a.ssmat", a);
	const AssetHandle mb = f.AddMaterial("/Game/m/b.ssmat", b);

	const auto c = f.Walk(nlohmann::json::parse(R"({"Entities":[
	  {"Components":{"Snowstorm::MaterialComponent":{"$asset":")" +
	                                            ma.ToString() + R"("}}},
	  {"Components":{"Snowstorm::MaterialComponent":{"$asset":")" +
	                                            mb.ToString() + R"("}}}]})"));

	CHECK(c.TextureRoles.at(tex.Value()) == TextureRole::Unknown);
}

TEST_CASE("A texture only named by an override is reached and takes no role", "[referenceclosure]")
{
	Fixture f;
	const AssetHandle tex = f.Add("/Game/t/o.png", AssetType::Texture);

	const auto c = f.Walk(Scene(R"({"Snowstorm::MaterialOverridesComponent":{"Overrides":[{"Name":"AlbedoTexture","Type":"Texture","Value":")" + tex.ToString() + R"("}]}})"));

	CHECK(c.Textures.contains(tex.Value()));
	CHECK(c.TextureRoles.empty());
}

TEST_CASE("A shared material is walked once and a failed load is reported", "[referenceclosure]")
{
	Fixture f;
	const AssetHandle ok = f.AddMaterial("/Game/m/ok.ssmat", MaterialAsset{});
	const AssetHandle missing = f.Add("/Game/m/gone.ssmat", AssetType::Material);

	const auto c = f.Walk(nlohmann::json::parse(R"({"Entities":[
	  {"Components":{"Snowstorm::MaterialComponent":{"$asset":")" +
	                                            ok.ToString() + R"("}}},
	  {"Components":{"Snowstorm::MaterialComponent":{"$asset":")" +
	                                            ok.ToString() + R"("}}},
	  {"Components":{"Snowstorm::MaterialComponent":{"$asset":")" +
	                                            missing.ToString() + R"("}}}]})"));

	CHECK(c.Materials.size() == 2);
	CHECK(c.Shaders == std::set<std::string>{kDefaultFragmentShader});
	REQUIRE(c.Unresolved.size() == 1);
	CHECK(c.Unresolved[0].find("gone.ssmat") != std::string::npos);
}

TEST_CASE("A material naming an unregistered texture is reported once", "[referenceclosure]")
{
	Fixture f;
	MaterialAsset mat;
	mat.AlbedoTexture = AssetHandle(1234);
	mat.EmissiveTexture = AssetHandle(1234);
	const AssetHandle matH = f.AddMaterial("/Game/m/dangling.ssmat", mat);

	const auto c = f.Walk(Scene(R"({"Snowstorm::MaterialComponent":{"$asset":")" + matH.ToString() + R"("}})"));

	REQUIRE(c.Unresolved.size() == 1);
	CHECK(c.Unresolved[0].find("dangling.ssmat") != std::string::npos);
	CHECK(c.Unresolved[0].find("1234") != std::string::npos);
}

TEST_CASE("Closures accumulate across scenes without duplicates", "[referenceclosure]")
{
	Fixture f;
	const AssetHandle mesh = f.Add("/Game/meshes/a.obj", AssetType::Mesh);
	const AssetHandle clip = f.Add("/Game/audio/a.wav", AssetType::Audio);
	const auto s1 = Scene(R"({"Snowstorm::MeshComponent":{"$asset":")" + mesh.ToString() + R"("}})");
	const auto s2 = Scene(R"({"Snowstorm::MeshComponent":{"$asset":")" + mesh.ToString() + R"("},"Snowstorm::AudioSourceComponent":{"Clip":")" + clip.ToString() + R"("}})");

	ReferenceClosure c;
	AddSceneToClosure(s1, f.Registry, f.Loader(), c);
	AddSceneToClosure(s2, f.Registry, f.Loader(), c);

	CHECK(c.Meshes.size() == 1);
	CHECK(c.Audio == std::set<uint64_t>{clip.Value()});
}

TEST_CASE("A malformed scene yields an empty closure", "[referenceclosure]")
{
	Fixture f;
	CHECK(f.Walk(nlohmann::json::parse("{}")).Meshes.empty());
	CHECK(f.Walk(nlohmann::json::parse(R"({"Entities":[{"Name":"no components"},{"Components":[1]}]})")).Meshes.empty());
}

TEST_CASE("The report lists each reached asset by path, sorted, with texture roles", "[referenceclosure]")
{
	Fixture f;
	const AssetHandle albedo = f.Add("/Game/t/b.png", AssetType::Texture);
	const AssetHandle mesh = f.Add("/Game/meshes/a.obj", AssetType::Mesh);
	f.Add("/Game/t/unused.png", AssetType::Texture);
	MaterialAsset mat;
	mat.AlbedoTexture = albedo;
	const AssetHandle mh = f.AddMaterial("/Game/m.ssmat", mat);
	const auto c = f.Walk(Scene(R"({"Snowstorm::MeshComponent":{"$asset":")" + mesh.ToString() + R"("},"Snowstorm::MaterialComponent":{"$asset":")" + mh.ToString() + R"("}})"));

	const std::string report = FormatClosureReport(c, f.Registry);
	CHECK(report.find("meshes 1\nmaterials 1\ntextures 1\n") == 0);
	CHECK(report.find("mesh /Game/meshes/a.obj\n") != std::string::npos);
	CHECK(report.find("texture /Game/t/b.png [albedo]\n") != std::string::npos);
	CHECK(report.find("unused.png") == std::string::npos);
	CHECK(report == FormatClosureReport(c, f.Registry));
}

TEST_CASE("Project paths resolve /Game against the asset directory and refuse other mounts", "[referenceclosure]")
{
	const std::filesystem::path assets = "proj/assets";
	CHECK(ResolveProjectAssetPath(assets, "/Game/materials/m.ssmat") == assets / "materials/m.ssmat");
	CHECK(ResolveProjectAssetPath(assets, "assets/materials/m.ssmat") == std::filesystem::path("proj") / "assets/materials/m.ssmat");
	CHECK(ResolveProjectAssetPath(assets, "/Engine/Shaders/X.hlsl").empty());
}

TEST_CASE("The Sandbox Sponza scene reaches its meshes and materials with nothing unresolved", "[referenceclosure]")
{
	const std::filesystem::path assets = std::filesystem::path(SS_REPO_ROOT) / "Projects/Sandbox/assets";
	ReferenceClosure c;
	REQUIRE(ComputeProjectClosure(assets, assets / "AssetRegistry.json", {assets / "scenes/Sponza.world"}, c));

	CHECK(c.Unresolved.empty());
	CHECK(c.Meshes.size() == 25);
	CHECK(c.Materials.size() == 25);
	CHECK(c.Textures.size() >= 60);
	CHECK_FALSE(c.Shaders.empty());
	for (const uint64_t t : c.Textures)
		CHECK(c.TextureRoles.contains(t));
}

TEST_CASE("A scene file that does not exist is reported, not skipped", "[referenceclosure]")
{
	const std::filesystem::path assets = std::filesystem::path(SS_REPO_ROOT) / "Projects/Sandbox/assets";
	ReferenceClosure c;
	REQUIRE(ComputeProjectClosure(assets, assets / "AssetRegistry.json", {assets / "scenes/DoesNotExist.world"}, c));
	REQUIRE(c.Unresolved.size() == 1);
	CHECK(c.Unresolved[0].find("DoesNotExist.world") != std::string::npos);
}

TEST_CASE("A material file that is not JSON is reported as unresolved", "[referenceclosure]")
{
	const std::filesystem::path assets = std::filesystem::temp_directory_path() / "ss_closure_badmat/assets";
	std::filesystem::create_directories(assets);
	std::ofstream(assets / "bad.ssmat") << "{ not json";
	std::ofstream(assets / "AssetRegistry.json") << R"({"Assets":[{"Handle":"42","Path":"/Game/bad.ssmat","Type":"Material"}]})";
	std::ofstream(assets / "s.world") << R"({"Entities":[{"Components":{"Snowstorm::MaterialComponent":{"$asset":"42"}}}]})";

	ReferenceClosure c;
	REQUIRE(ComputeProjectClosure(assets, assets / "AssetRegistry.json", {assets / "s.world"}, c));
	std::filesystem::remove_all(assets.parent_path());

	REQUIRE(c.Unresolved.size() == 1);
	CHECK(c.Unresolved[0].find("bad.ssmat") != std::string::npos);
}

TEST_CASE("Run-time texture roles come from every material of the registry, not only the reached ones", "[referenceclosure]")
{
	Fixture f;
	const AssetHandle tex = f.Add("/Game/t/x.png", AssetType::Texture);
	MaterialAsset used;
	used.AlbedoTexture = tex;
	const AssetHandle usedH = f.AddMaterial("/Game/m/used.ssmat", used);
	MaterialAsset unused;
	unused.NormalTexture = tex;
	f.AddMaterial("/Game/m/unused.ssmat", unused);

	const auto c = f.Walk(Scene(R"({"Snowstorm::MaterialComponent":{"$asset":")" + usedH.ToString() + R"("}})"));

	CHECK(c.TextureRoles.at(tex.Value()) == TextureRole::Albedo);
	CHECK(ComputeRegistryTextureRoles(f.Registry, f.Loader()).at(tex.Value()) == TextureRole::Unknown);
	// Unknown leaves the mip space to the request, and the albedo slot asks for sRGB.
	CHECK(PlanTextureVariants(c, f.Registry, f.Loader()) ==
	      std::set<TextureVariantCook>{{tex.Value(), TextureRole::Unknown, true}});
}

TEST_CASE("Texture variants are one per artifact a run asks for", "[referenceclosure]")
{
	Fixture f;
	const AssetHandle shared = f.Add("/Game/t/shared.png", AssetType::Texture);
	const AssetHandle mask = f.Add("/Game/t/mask.png", AssetType::Texture);
	const AssetHandle sprite = f.Add("/Game/t/sprite.png", AssetType::Texture);
	const AssetHandle overridden = f.Add("/Game/t/override.png", AssetType::Texture);
	MaterialAsset mat;
	mat.AlbedoTexture = shared;
	mat.EmissiveTexture = shared;
	mat.AOTexture = mask;
	mat.MetallicRoughnessTexture = mask;
	const AssetHandle matH = f.AddMaterial("/Game/m/a.ssmat", mat);

	const auto c = f.Walk(Scene(R"({"Snowstorm::MaterialComponent":{"$asset":")" + matH.ToString() +
	                            R"("},"Snowstorm::SpriteComponent":{"Texture":")" + sprite.ToString() +
	                            R"("},"Snowstorm::MaterialOverridesComponent":{"Overrides":[{"Texture":")" +
	                            overridden.ToString() + R"("}]}})"));

	CHECK(PlanTextureVariants(c, f.Registry, f.Loader()) ==
	      std::set<TextureVariantCook>{{shared.Value(), TextureRole::Albedo, true},
	                                   {mask.Value(), TextureRole::Mask, false},
	                                   {sprite.Value(), TextureRole::Sprite, true},
	                                   {overridden.Value(), TextureRole::Unknown, true}});
}
