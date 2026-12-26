// Offline shader cook: compiles Engine/Shaders/*.hlsl to SPIR-V with the same dxc command line the
// runtime uses (Snowstorm/Render/ShaderCompile.hpp), for the RGA occupancy gate on a machine with no GPU.
//
//   ShaderCook --dxc <dxc.exe> --shaders <dir> --out <dir> --permutations <file> [--variants rt,base] [--opt -1..3] [--no-fp16] [--dry-run]
//   ShaderCook --store <dir> [--dxc --shaders --permutations --opt --no-fp16 --dry-run]
//
// Output names: <stem>[__<feature>]_<variant>.spv, the form rga-occupancy.py parses. With --store it cooks
// the runtime store instead (Snowstorm/Render/ShaderManifest.hpp): every capability combination, blobs
// named by content, and shaders.manifest.json.

#include "Snowstorm/Render/ShaderCompile.hpp"
#include "Snowstorm/Render/ShaderManifest.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace fs = std::filesystem;
using namespace Snowstorm;

namespace
{
	struct Feature
	{
		std::string tag;
		std::vector<std::string> defines;
		bool storeOnly = false; // cooked into the runtime store, not into the RGA modules
	};

	std::string Trim(const std::string& s)
	{
		const auto b = s.find_first_not_of(" \t\r");
		if (b == std::string::npos)
			return {};
		return s.substr(b, s.find_last_not_of(" \t\r") - b + 1);
	}

	std::map<std::string, std::vector<Feature>> LoadPermutations(const fs::path& file)
	{
		std::map<std::string, std::vector<Feature>> out;
		std::ifstream in(file);
		std::string line;
		while (std::getline(in, line))
		{
			line = Trim(line);
			if (line.empty() || line[0] == '#')
				continue;
			std::vector<std::string> cols;
			std::stringstream ss(line);
			std::string col;
			while (std::getline(ss, col, '|'))
				cols.push_back(Trim(col));
			if (cols.size() < 2 || cols[0].empty() || cols[1].empty())
				continue;
			Feature f{cols[1], {}};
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

	// 'Reflection.comp.hlsl' -> cs_6_5; a stage-less name is compute, as in the engine.
	std::string StageFor(const fs::path& src)
	{
		const std::string stem = src.stem().string();
		const auto dot = stem.rfind('.');
		const std::string stage = dot == std::string::npos ? "" : stem.substr(dot + 1);
		return stage == "vert" || stage == "frag" ? stage : "comp";
	}

	std::vector<std::string> Split(const std::string& s)
	{
		std::vector<std::string> r;
		std::stringstream ss(s);
		std::string t;
		while (std::getline(ss, t, ','))
			if (!t.empty())
				r.push_back(t);
		return r;
	}

	std::string Narrow(const std::wstring& w)
	{
		return {w.begin(), w.end()};
	}

#ifdef _WIN32
	int RunDxc(std::wstring cmd, std::string& output)
	{
		SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
		HANDLE rd = nullptr, wr = nullptr;
		if (!CreatePipe(&rd, &wr, &sa, 0))
			return -1;
		SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
		STARTUPINFOW si{};
		si.cb = sizeof(si);
		si.dwFlags = STARTF_USESTDHANDLES;
		si.hStdOutput = wr;
		si.hStdError = wr;
		PROCESS_INFORMATION pi{};
		const BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
		CloseHandle(wr);
		if (!ok)
		{
			CloseHandle(rd);
			return -1;
		}
		char buf[4096];
		DWORD n = 0;
		while (ReadFile(rd, buf, sizeof(buf), &n, nullptr) && n > 0)
			output.append(buf, n);
		WaitForSingleObject(pi.hProcess, INFINITE);
		DWORD code = 1;
		GetExitCodeProcess(pi.hProcess, &code);
		CloseHandle(rd);
		CloseHandle(pi.hThread);
		CloseHandle(pi.hProcess);
		return static_cast<int>(code);
	}
#endif

	std::vector<fs::path> ShaderSources(const fs::path& shaders)
	{
		std::vector<fs::path> sources;
		for (const auto& e : fs::directory_iterator(shaders))
			if (e.is_regular_file() && e.path().extension() == ".hlsl")
				sources.push_back(e.path());
		std::sort(sources.begin(), sources.end());
		return sources;
	}

	// Every define list the runtime can request for a shader: each feature line (plus the plain request when
	// all of its lines are store-only), crossed with the two independent device axes.
	std::vector<std::pair<Feature, std::string>> StoreRequests(const std::vector<Feature>& listed, const bool fp16)
	{
		std::vector<Feature> feats = listed;
		if (std::all_of(feats.begin(), feats.end(), [](const Feature& f)
		                { return f.storeOnly; }))
			feats.insert(feats.begin(), Feature{});

		std::vector<std::pair<Feature, std::string>> out;
		for (const Feature& f : feats)
			for (const bool rt : {false, true})
				for (const bool half : {false, true})
				{
					if (half && !fp16)
						continue;
					// Same order as VulkanShader::Compile: features, then SS_RAYTRACING, then SS_FP16.
					Feature request = f;
					if (rt)
						request.defines.emplace_back("SS_RAYTRACING=1");
					if (half)
						request.defines.emplace_back("SS_FP16=1");
					out.emplace_back(std::move(request), rt ? (half ? "rt+fp16" : "rt") : (half ? "fp16" : "base"));
				}
		return out;
	}

	std::string ReadBytes(const fs::path& p)
	{
		std::ifstream in(p, std::ios::binary);
		return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
	}

	void ClearStore(const fs::path& store)
	{
		fs::create_directories(store);
		fs::remove(store / "shaders.manifest.json");
		for (const auto& e : fs::directory_iterator(store))
			if (e.path().extension() == ".spv")
				fs::remove(e.path());
	}

	// Runs one compile into `tmp` and files the result under its content name, which is returned. Empty on
	// failure, with the dxc output in `log`.
	std::string CompileBlob(const std::wstring& cmd, const fs::path& tmp, const fs::path& store, std::string& log)
	{
#ifdef _WIN32
		fs::remove(tmp);
		if (RunDxc(cmd, log) != 0 || !fs::exists(tmp))
			return {};
		const std::string spirv = ReadBytes(tmp);
		std::string blob = ShaderBlobName(spirv.data(), spirv.size());
		if (!fs::exists(store / blob))
			fs::rename(tmp, store / blob);
		fs::remove(tmp);
		return blob;
#else
		return {};
#endif
	}

	// Cooks the runtime store: content-addressed blobs plus shaders.manifest.json. The manifest is written
	// only when every request compiled.
	int CookStore(const fs::path& dxc, const fs::path& shaders, const fs::path& store,
	              const std::map<std::string, std::vector<Feature>>& features, const int optLevel, const bool fp16,
	              const bool dryRun)
	{
		const fs::path manifestPath = store / "shaders.manifest.json";
		const fs::path tmp = store / "cooking.tmp";
		if (!dryRun)
			ClearStore(store);

		CookedShaderManifest manifest;
		manifest.dxcId = ShaderDxcId(dxc);
		const uint64_t headers = HashShaderHeaders(shaders / "Include");
		size_t fail = 0;
		for (const fs::path& src : ShaderSources(shaders))
		{
			const std::string stage = StageFor(src);
			const ShaderStageRecipe recipe = RecipeFor(stage);
			const std::string text = ReadShaderText(src);
			const auto it = features.find(src.stem().string());
			for (const auto& [request, capability] : StoreRequests(it == features.end() ? std::vector<Feature>{} : it->second, fp16))
			{
				CookedShaderEntry entry;
				entry.source = "Engine/Shaders/" + src.filename().string();
				entry.stage = stage;
				entry.defines = request.defines;
				entry.key = ComputeShaderKey(text, headers, recipe.flagsTag, request.defines, false, optLevel);
				entry.feature = request.tag;
				entry.capability = capability;

				DxcRequest r;
				r.dxcExe = dxc.wstring();
				r.profile = recipe.profile;
				r.input = src.wstring();
				r.output = tmp.wstring();
				r.includeDir = shaders.wstring();
				r.defines = request.defines;
				r.optLevel = optLevel;
				const std::wstring cmd = BuildDxcCommandLine(r);

				if (dryRun)
				{
					std::cout << "store " << entry.source << " [" << capability << "]: " << Narrow(cmd) << "\n";
					manifest.entries.push_back(std::move(entry));
					continue;
				}
				std::string log;
				entry.blob = CompileBlob(cmd, tmp, store, log);
				if (entry.blob.empty())
				{
					++fail;
					std::cout << "  FAIL " << entry.source << " [" << capability << "]: " << log.substr(0, 400) << "\n";
					continue;
				}
				manifest.entries.push_back(std::move(entry));
			}
		}

		const size_t cooked = manifest.entries.size();
		if (!dryRun && !fail)
		{
			SortCookedShaderEntries(manifest);
			std::ofstream out(manifestPath, std::ios::binary | std::ios::trunc);
			out << CookedManifestToJson(manifest);
			if (!out)
			{
				std::cout << "FAIL: could not write " << manifestPath.string() << "\n";
				return 1;
			}
		}
		std::cout << (dryRun ? "planned " : "cooked ") << cooked << " ok, " << fail << " failed -> " << store.string() << "\n";
		return fail ? 1 : 0;
	}
}

int main(int argc, char** argv)
{
	fs::path dxc = "Tools/dxc/dxc.exe", shaders = "Engine/Shaders", out = "Engine/cache/shaders-cook",
	         perms = "Scripts/shader-permutations.txt";
	std::string variantArg = "rt";
	fs::path store;
	bool dryRun = false;
	int optLevel = kShaderOptDefault;
	bool fp16 = true;

	for (int i = 1; i < argc; ++i)
	{
		const std::string a = argv[i];
		const bool hasValue = i + 1 < argc;
		if (a == "--dry-run")
			dryRun = true;
		else if (a == "--dxc" && hasValue)
			dxc = argv[++i];
		else if (a == "--shaders" && hasValue)
			shaders = argv[++i];
		else if (a == "--out" && hasValue)
			out = argv[++i];
		else if (a == "--store" && hasValue)
			store = argv[++i];
		else if (a == "--permutations" && hasValue)
			perms = argv[++i];
		else if (a == "--opt" && hasValue)
			optLevel = std::atoi(argv[++i]);
		else if (a == "--no-fp16")
			fp16 = false;
		else if (a == "--variants" && hasValue)
			variantArg = argv[++i];
		else
		{
			std::cerr << "FAIL: unknown or incomplete argument '" << a << "'\n";
			return 1;
		}
	}

	// Device-capability axes the runtime injects. rt is the heaviest register case, base the ForceNonRT path.
	const std::map<std::string, std::vector<std::string>> capability{
	    {"base", {}}, {"rt", {"SS_RAYTRACING=1", "SS_FP16=1"}}};
	std::vector<std::string> variants;
	for (const std::string& v : Split(variantArg))
		if (capability.count(v))
			variants.push_back(v);
	if (variants.empty())
	{
		std::cerr << "FAIL: no valid variants in '" << variantArg << "' (known: base, rt)\n";
		return 1;
	}
	if (!fs::is_directory(shaders))
	{
		std::cerr << "FAIL: shader dir not found at " << shaders << "\n";
		return 1;
	}
	if (!dryRun && !fs::is_regular_file(dxc))
	{
		std::cerr << "FAIL: dxc not found at " << dxc << "\n";
		return 1;
	}
#ifndef _WIN32
	if (!dryRun)
	{
		std::cerr << "FAIL: dxc.exe runs on Windows only; use --dry-run to print the command lines\n";
		return 1;
	}
#endif

	const auto features = LoadPermutations(perms);

	if (!store.empty())
		return CookStore(dxc, shaders, store, features, optLevel, fp16, dryRun);

	const std::vector<fs::path> sources = ShaderSources(shaders);

	if (!dryRun)
	{
		fs::create_directories(out);
		// Anything left from an earlier run would be analysed as a live module by rga-occupancy.py.
		size_t stale = 0;
		for (const auto& e : fs::directory_iterator(out))
			if (e.path().extension() == ".spv" && fs::remove(e.path()))
				++stale;
		if (stale)
			std::cout << "cleared " << stale << " stale .spv\n";
	}

	size_t ok = 0, fail = 0;
	for (const fs::path& src : sources)
	{
		const std::string stem = src.stem().string();
		std::vector<Feature> feats;
		if (const auto it = features.find(stem); it != features.end())
			for (const Feature& f : it->second)
				if (!f.storeOnly)
					feats.push_back(f);
		if (feats.empty())
			feats.push_back({});

		for (const Feature& f : feats)
		{
			for (const std::string& v : variants)
			{
				DxcRequest r;
				r.dxcExe = dxc.wstring();
				r.profile = RecipeFor(StageFor(src)).profile;
				r.input = src.wstring();
				r.includeDir = shaders.wstring();
				r.defines = f.defines;
				r.optLevel = optLevel;
				for (const std::string& d : capability.at(v))
					if (fp16 || d != "SS_FP16=1")
						r.defines.push_back(d);
				const std::string name = stem + (f.tag.empty() ? "" : "__" + f.tag) + "_" + v + ".spv";
				const fs::path spv = out / name;
				r.output = spv.wstring();
				const std::wstring cmd = BuildDxcCommandLine(r);

				if (dryRun)
				{
					std::cout << name << ": " << Narrow(cmd) << "\n";
					++ok;
					continue;
				}
#ifdef _WIN32
				std::string log;
				const int code = RunDxc(cmd, log);
				if (code == 0 && fs::exists(spv))
					++ok;
				else
				{
					++fail;
					std::cout << "  FAIL " << name << ": " << log.substr(0, 400) << "\n";
				}
#endif
			}
		}
	}

	std::cout << (dryRun ? "planned " : "cooked ") << ok << " ok, " << fail << " failed -> " << out.string() << "\n";
	return fail ? 1 : 0;
}
