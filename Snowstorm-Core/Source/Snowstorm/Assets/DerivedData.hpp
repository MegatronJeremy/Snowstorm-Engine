#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <ostream>
#include <span>
#include <string_view>

namespace Snowstorm
{
	// Content address of a cooked artifact: a hash of the source bytes, the artifact's format version and
	// every other input that changes the output (Unreal's DDC key model). Different versions of one asset
	// get different entries, so two checkouts that disagree about an asset never overwrite each other.
	[[nodiscard]] uint64_t DerivedDataKey(uint64_t sourceHash, uint32_t formatVersion, std::span<const std::byte> inputs);

	// Engine/cache under the engine root, unless SetDerivedDataRoot moved it.
	[[nodiscard]] std::filesystem::path DerivedDataRoot();

	// Sends every artifact named through DerivedDataPath, and the source hash index, to another directory
	// (AssetCook --out). Not synchronized: call it before the first cook or cache lookup.
	void SetDerivedDataRoot(const std::filesystem::path& root);

	// <cache root>/<kind>/<16 hex digits of key><extension>
	[[nodiscard]] std::filesystem::path DerivedDataPath(std::string_view kind, uint64_t key, std::string_view extension);

	// Writes through a temp file unique to this call, then renames it over `path`, so a reader never sees
	// a partial file and two writers of one entry never share a temp. Writers of one content-addressed
	// entry produce identical bytes, so a rename that loses to an existing entry still counts as written.
	bool WriteFileAtomic(const std::filesystem::path& path, const std::function<bool(std::ostream&)>& write);

	// WriteFileAtomic of the bytes of `from`. False when `from` is not a readable file.
	bool CopyFileAtomic(const std::filesystem::path& from, const std::filesystem::path& to);

	// Fills a missing `target` (a path under DerivedDataRoot()) from the same relative path in another cache
	// root. True only when it copied.
	bool TakeDerivedData(const std::filesystem::path& sharedRoot, const std::filesystem::path& target);
}
