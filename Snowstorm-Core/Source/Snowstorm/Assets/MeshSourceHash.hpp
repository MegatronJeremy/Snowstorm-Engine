#pragma once

#include <cstdint>
#include <filesystem>

namespace Snowstorm
{
	// The content hash a mesh's cooked artifacts are keyed by. A .gltf keeps its geometry in the files its
	// buffers[].uri names, so their content is part of the key. Other
	// formats hash the source file alone. Files are read through SourceHashIndex. 0 (a cache miss) when the source or a buffer cannot be read.
	[[nodiscard]] uint64_t MeshSourceHash(const std::filesystem::path& source);
}
