#pragma once

#include "Snowstorm/Assets/AssetRegistry.hpp"
#include "Snowstorm/Assets/MaterialAsset.hpp"

#include <compare>
#include <functional>
#include <map>
#include <nlohmann/json_fwd.hpp>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

namespace Snowstorm
{
	// Everything a set of scenes reaches, by type, plus the texture role each reached texture cooks with.
	// Ordered containers so two runs over the same input produce the same list (the cook manifest is diffed).
	struct ReferenceClosure
	{
		std::set<uint64_t> Meshes;
		std::set<uint64_t> Materials;
		std::set<uint64_t> Textures;
		std::set<uint64_t> Audio;
		std::set<uint64_t> SpriteTextures; // subset of Textures that also cook as TextureRole::Sprite
		std::set<std::string> Shaders;     // fragment-shader paths named by reached materials

		// Same stamping rule as AssetManagerSingleton::RebuildTextureRoles, but over reached materials only.
		// A texture whose users disagree is Unknown.
		std::map<uint64_t, TextureRole> TextureRoles;

		// An unreadable scene or material, or a material naming an unregistered texture. Reported, never dropped
		// silently: a cook that skips them ships a package that fails at runtime. An unregistered number in a
		// scene is not listed, since it cannot be told from an entity id.
		std::vector<std::string> Unresolved;
	};

	// Loads the material a registry row names. The cook passes MaterialAssetIO::Load over the resolved path;
	// tests pass a map lookup, which keeps the walk free of disk and project state.
	using MaterialLoader = std::function<bool(const AssetMetadata&, MaterialAsset&)>;

	// The one table of a material's texture slots: the role each stamps and the colour space the runtime
	// requests it in. An empty slot (handle 0) is skipped.
	void ForEachMaterialTexture(const MaterialAsset& material,
	                            const std::function<void(AssetHandle, TextureRole, bool srgb)>& visit);

	// The role every material-named texture has at run time: over EVERY material of the registry, not only the
	// reached ones, because a disagreeing material no scene uses still makes the texture Unknown there, and the
	// role is part of the cooked artifact's name. A material that does not load stamps nothing.
	[[nodiscard]] std::map<uint64_t, TextureRole> ComputeRegistryTextureRoles(const AssetRegistry& registry,
	                                                                          const MaterialLoader& loadMaterial);

	// One cooked variant of a texture, the inputs Texture::DecodeCPU takes besides the file.
	struct TextureVariantCook
	{
		uint64_t Texture = 0;
		TextureRole Role = TextureRole::Unknown;
		bool Srgb = true;

		auto operator<=>(const TextureVariantCook&) const = default;
	};

	// Every texture variant a run of the closure's scenes asks for: each reached material slot, the sprite
	// variant of sprite textures, and the sRGB request of a texture only a material override names. Overrides
	// are not told apart, so the sRGB request of an override on an Unknown texture that a linear slot also
	// names is missed.
	[[nodiscard]] std::set<TextureVariantCook> PlanTextureVariants(const ReferenceClosure& closure, const AssetRegistry& registry,
	                                                               const MaterialLoader& loadMaterial);

	// Loads a registry material from a project on disk. False when it cannot be read or parsed.
	[[nodiscard]] MaterialLoader ProjectMaterialLoader(const std::filesystem::path& assetDir);

	// Walk scene -> meshes / materials / textures / audio -> material textures and shaders.
	// A handle is any string in the scene JSON that spells a decimal UUID the registry knows: the reflected
	// property list has no type column, and a registered 64-bit random id cannot collide with an entity UUID
	// in practice. The registry row, not the property name, decides the asset's type. Does not touch disk.
	void AddSceneToClosure(const nlohmann::json& scene, const AssetRegistry& registry, const MaterialLoader& loadMaterial, ReferenceClosure& closure);

	// A project on disk, resolved without an active Project or a device: `/Game/x` is `<assetDir>/x`, a bare
	// path is project-relative (`<assetDir>/..`), any other mount resolves to nothing.
	[[nodiscard]] std::filesystem::path ResolveProjectAssetPath(const std::filesystem::path& assetDir, const std::filesystem::path& path);

	// Loads the registry and every scene file, loading materials through MaterialAssetIO. A registry, scene or
	// material that cannot be read or parsed is added to closure.Unresolved; returns false only when the
	// registry itself cannot be loaded.
	bool ComputeProjectClosure(const std::filesystem::path& assetDir, const std::filesystem::path& registryFile, const std::vector<std::filesystem::path>& scenes, ReferenceClosure& closure);

	// Deterministic text listing: a count per type, then one line per reached asset (registry path, texture
	// role) sorted by path, then Unresolved. Meant to be diffed.
	[[nodiscard]] std::string FormatClosureReport(const ReferenceClosure& closure, const AssetRegistry& registry);
}
