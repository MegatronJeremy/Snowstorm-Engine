#include "Snowstorm/Assets/ReferenceClosure.hpp"

#include "Snowstorm/Assets/MaterialAssetIO.hpp"
#include "Snowstorm/Render/TextureCook.hpp"

#include <algorithm>
#include <fstream>
#include <string_view>
#include <nlohmann/json.hpp>

namespace Snowstorm
{
	namespace
	{
		constexpr const char* kSpriteComponent = "Snowstorm::SpriteComponent";

		bool IsDecimal(const std::string& s)
		{
			return !s.empty() && s.size() <= 20 && std::ranges::all_of(s, [](const char c)
			                                                           { return c >= '0' && c <= '9'; });
		}

		// A texture whose users disagree is Unknown, so no one material decides its encoding for the others.
		void MergeRole(std::map<uint64_t, TextureRole>& roles, const uint64_t texture, const TextureRole role)
		{
			const auto [it, inserted] = roles.try_emplace(texture, role);
			if (!inserted && it->second != role)
				it->second = TextureRole::Unknown;
		}

		struct Walker
		{
			const AssetRegistry& Registry;
			const MaterialLoader& LoadMaterial;
			ReferenceClosure& Closure;

			void Visit(const nlohmann::json& node, const bool spriteTexture)
			{
				if (node.is_string())
				{
					const std::string& s = node.get_ref<const std::string&>();
					if (IsDecimal(s))
						Reach(s, spriteTexture);
				}
				else if (node.is_array())
				{
					for (const auto& v : node)
						Visit(v, false);
				}
				else if (node.is_object())
				{
					for (const auto& [key, v] : node.items())
						Visit(v, false);
				}
			}

			void Reach(const std::string& text, const bool spriteTexture)
			{
				const AssetMetadata* meta = Registry.GetMetadata(UUID::FromString(text));
				if (!meta)
					return; // entity ids and numbers-as-strings land here; only registered handles are assets

				switch (meta->Type)
				{
				case AssetType::Mesh:
					Closure.Meshes.insert(meta->Handle.Value());
					break;
				case AssetType::Audio:
					Closure.Audio.insert(meta->Handle.Value());
					break;
				case AssetType::Texture:
					// A sprite cooks its own variant beside any material cook of the same image, so it never
					// stamps a role; an override-named texture takes its role from the materials, if any.
					Closure.Textures.insert(meta->Handle.Value());
					if (spriteTexture)
						Closure.SpriteTextures.insert(meta->Handle.Value());
					break;
				case AssetType::Material:
					ReachMaterial(*meta);
					break;
				default:
					break;
				}
			}

			void StampRole(const AssetMetadata& material, const AssetHandle texture, const TextureRole role)
			{
				if (!Registry.GetMetadata(texture))
				{
					std::string entry = "material " + material.Handle.ToString() + " (" + material.Path.generic_string() + ") names unregistered texture " + texture.ToString();
					if (std::ranges::find(Closure.Unresolved, entry) == Closure.Unresolved.end())
						Closure.Unresolved.push_back(std::move(entry));
				}
				Closure.Textures.insert(texture.Value());
				MergeRole(Closure.TextureRoles, texture.Value(), role);
			}

			void ReachMaterial(const AssetMetadata& meta)
			{
				if (!Closure.Materials.insert(meta.Handle.Value()).second)
					return;

				MaterialAsset mat;
				if (!LoadMaterial(meta, mat))
				{
					Closure.Unresolved.push_back("material " + meta.Handle.ToString() + " (" + meta.Path.generic_string() + ") failed to load");
					return;
				}

				Closure.Shaders.insert(mat.FragmentShader);
				ForEachMaterialTexture(mat, [&](const AssetHandle texture, const TextureRole role, bool)
				                       { StampRole(meta, texture, role); });
			}
		};
	}

	void ForEachMaterialTexture(const MaterialAsset& material,
	                            const std::function<void(AssetHandle, TextureRole, bool srgb)>& visit)
	{
		const auto slot = [&visit](const AssetHandle texture, const TextureRole role, const bool srgb)
		{
			if (texture.Value() != 0)
				visit(texture, role, srgb);
		};
		slot(material.AlbedoTexture, TextureRole::Albedo, true);
		slot(material.EmissiveTexture, TextureRole::Albedo, true);
		slot(material.NormalTexture, TextureRole::Normal, false);
		slot(material.MetallicRoughnessTexture, TextureRole::Mask, false);
		slot(material.AOTexture, TextureRole::Mask, false);
	}

	std::map<uint64_t, TextureRole> ComputeRegistryTextureRoles(const AssetRegistry& registry, const MaterialLoader& loadMaterial)
	{
		std::map<uint64_t, TextureRole> roles;
		registry.Iterate([&](const AssetMetadata& meta)
		                 {
			MaterialAsset mat;
			if (meta.Type != AssetType::Material || !loadMaterial(meta, mat))
				return;
			ForEachMaterialTexture(mat, [&roles](const AssetHandle texture, const TextureRole role, bool)
			                       { MergeRole(roles, texture.Value(), role); }); });
		return roles;
	}

	std::set<TextureVariantCook> PlanTextureVariants(const ReferenceClosure& closure, const AssetRegistry& registry,
	                                                 const MaterialLoader& loadMaterial)
	{
		const std::map<uint64_t, TextureRole> roles = ComputeRegistryTextureRoles(registry, loadMaterial);
		std::set<TextureVariantCook> variants;
		std::set<uint64_t> inSlot;

		const auto add = [&](const uint64_t texture, const bool srgb)
		{
			const auto it = roles.find(texture);
			const TextureRole role = it != roles.end() ? it->second : TextureRole::Unknown;
			// A known role decides the mip space itself, so both requests name one artifact.
			const bool space = MipSpaceFor(role, srgb) == MipSpace::SRGB;
			variants.insert({texture, role, space});
		};

		for (const uint64_t handle : closure.Materials)
		{
			const AssetMetadata* meta = registry.GetMetadata(AssetHandle(handle));
			MaterialAsset mat;
			if (!meta || !loadMaterial(*meta, mat))
				continue; // already in closure.Unresolved
			ForEachMaterialTexture(mat, [&](const AssetHandle texture, TextureRole, const bool srgb)
			                       {
				inSlot.insert(texture.Value());
				add(texture.Value(), srgb); });
		}

		for (const uint64_t texture : closure.SpriteTextures)
			variants.insert({texture, TextureRole::Sprite, true});

		for (const uint64_t texture : closure.Textures)
			if (!inSlot.contains(texture) && !closure.SpriteTextures.contains(texture))
				add(texture, true);

		return variants;
	}

	MaterialLoader ProjectMaterialLoader(const std::filesystem::path& assetDir)
	{
		return [assetDir](const AssetMetadata& meta, MaterialAsset& out)
		{
			const std::filesystem::path file = ResolveProjectAssetPath(assetDir, meta.Path);
			try
			{
				return !file.empty() && MaterialAssetIO::Load(file, out);
			}
			catch (const nlohmann::json::exception&)
			{
				return false; // Load throws on malformed JSON
			}
		};
	}

	void AddSceneToClosure(const nlohmann::json& scene, const AssetRegistry& registry, const MaterialLoader& loadMaterial, ReferenceClosure& closure)
	{
		Walker walker{registry, loadMaterial, closure};

		const auto entities = scene.find("Entities");
		if (entities == scene.end() || !entities->is_array())
			return;

		for (const auto& entity : *entities)
		{
			const auto components = entity.find("Components");
			if (components == entity.end() || !components->is_object())
				continue;

			for (const auto& [name, body] : components->items())
			{
				if (name == kSpriteComponent && body.is_object())
				{
					for (const auto& [prop, value] : body.items())
						walker.Visit(value, prop == "Texture" || prop == "Emissive");
				}
				else
				{
					walker.Visit(body, false);
				}
			}
		}
	}

	std::filesystem::path ResolveProjectAssetPath(const std::filesystem::path& assetDir, const std::filesystem::path& path)
	{
		if (path.is_absolute())
			return path;

		const std::string s = path.generic_string();
		constexpr std::string_view kGame = "/Game/";
		if (s.starts_with(kGame))
			return assetDir / s.substr(kGame.size());
		if (s.starts_with("/"))
			return {};
		return assetDir.parent_path() / path;
	}

	bool ComputeProjectClosure(const std::filesystem::path& assetDir, const std::filesystem::path& registryFile, const std::vector<std::filesystem::path>& scenes, ReferenceClosure& closure)
	{
		AssetRegistry registry;
		if (!registry.LoadFromFile(registryFile))
			return false;

		const MaterialLoader loader = ProjectMaterialLoader(assetDir);

		for (const auto& scenePath : scenes)
		{
			std::ifstream in(scenePath);
			nlohmann::json scene = in.is_open() ? nlohmann::json::parse(in, nullptr, false) : nlohmann::json(nlohmann::json::value_t::discarded);
			if (scene.is_discarded())
			{
				closure.Unresolved.push_back("scene " + scenePath.generic_string() + " could not be read or parsed");
				continue;
			}
			AddSceneToClosure(scene, registry, loader, closure);
		}
		return true;
	}

	std::string FormatClosureReport(const ReferenceClosure& closure, const AssetRegistry& registry)
	{
		auto pathOf = [&registry](const uint64_t handle)
		{
			const AssetMetadata* meta = registry.GetMetadata(AssetHandle(handle));
			return meta ? meta->Path.generic_string() : std::string("<unregistered " + std::to_string(handle) + ">");
		};
		auto roleName = [](const TextureRole role)
		{
			switch (role)
			{
			case TextureRole::Albedo:
				return "albedo";
			case TextureRole::Normal:
				return "normal";
			case TextureRole::Mask:
				return "mask";
			case TextureRole::Sprite:
				return "sprite";
			default:
				return "unknown";
			}
		};

		std::string out;
		out += "meshes " + std::to_string(closure.Meshes.size()) + "\n";
		out += "materials " + std::to_string(closure.Materials.size()) + "\n";
		out += "textures " + std::to_string(closure.Textures.size()) + "\n";
		out += "audio " + std::to_string(closure.Audio.size()) + "\n";
		out += "shaders " + std::to_string(closure.Shaders.size()) + "\n";
		out += "unresolved " + std::to_string(closure.Unresolved.size()) + "\n";

		auto section = [&](const char* title, const std::set<uint64_t>& handles, const auto& suffix)
		{
			std::vector<std::string> lines;
			for (const uint64_t h : handles)
				lines.push_back(pathOf(h) + suffix(h));
			std::ranges::sort(lines);
			for (const auto& line : lines)
				out += std::string(title) + " " + line + "\n";
		};
		const auto none = [](uint64_t)
		{ return std::string(); };
		section("mesh", closure.Meshes, none);
		section("material", closure.Materials, none);
		section("texture", closure.Textures, [&](const uint64_t h)
		        {
			        const auto it = closure.TextureRoles.find(h);
			        std::string tag = std::string(" [") + roleName(it == closure.TextureRoles.end() ? TextureRole::Unknown : it->second);
			        if (closure.SpriteTextures.contains(h))
				        tag += ",sprite";
			        return tag + "]"; });
		section("audio", closure.Audio, none);
		for (const auto& shader : closure.Shaders)
			out += "shader " + shader + "\n";
		for (const auto& u : closure.Unresolved)
			out += "unresolved: " + u + "\n";
		return out;
	}
}
