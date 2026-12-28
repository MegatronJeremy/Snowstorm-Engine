// Snowstorm/Utility/FileDialog.hpp
#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace Snowstorm
{
	// One filter entry for a native file dialog, e.g. {"Snowstorm Project", {"ssproj"}}.
	struct FileDialogFilter
	{
		std::string Name;
		std::vector<std::string> Extensions; // no leading dot, SaveFile appends the first filter's first one
	};

	// The wildcard list native dialogs take, e.g. "*.png;*.jpg".
	inline std::string FileDialogPattern(const FileDialogFilter& filter)
	{
		std::string pattern;
		for (const std::string& extension : filter.Extensions)
		{
			if (!pattern.empty())
				pattern += ';';
			pattern += "*." + extension;
		}
		return pattern;
	}

	// Native OS file/folder pickers. Implemented per-platform (see Platform/Windows/WindowsFileDialog.cpp).
	// Every function returns an empty path if the user cancels.
	namespace FileDialog
	{
		std::filesystem::path OpenFile(const std::vector<FileDialogFilter>& filters = {}, const std::filesystem::path& defaultPath = {});
		std::filesystem::path SaveFile(const std::vector<FileDialogFilter>& filters = {}, const std::filesystem::path& defaultPath = {});
		std::filesystem::path OpenFolder(const std::filesystem::path& defaultPath = {});
	}
}
