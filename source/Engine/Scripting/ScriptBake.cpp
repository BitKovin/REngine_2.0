#include "ScriptBake.h"

#if defined(ENGINE_RSCRIPT_AOT)

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

#include <rscript.h>
#include <rscript_aotc/rscript_aotc.h>

#include "ScriptHost.h"
#include "RsApi.h"
#include <FileSystem/FileSystem.h>

namespace fs = std::filesystem;

namespace
{
    constexpr const char* kScriptsRoot = "GameData/scripts";
    constexpr size_t kChunkBytes = 512 * 1024;

    bool EndsWithNoCase(const std::string& s, const std::string& suffix)
    {
        if (s.size() < suffix.size()) return false;
        for (size_t i = 0; i < suffix.size(); ++i)
            if (std::tolower(static_cast<unsigned char>(s[s.size() - suffix.size() + i])) != suffix[i]) return false;
        return true;
    }

    // Every .rscript below `dir` (VFS path), recursively. GetFilesInPath is not recursive and lists files and folders alike: every entry
    // that is not a script is tried as a folder (a file has no entries).
    void CollectScripts(const std::string& dir, std::vector<std::string>& out)
    {
        for (const std::string& name : FileSystemEngine::GetFilesInPath(dir))
        {
            const std::string path = dir + "/" + name;
            if (EndsWithNoCase(name, ".rscript")) out.push_back(path);
            else CollectScripts(path, out);
        }
    }

    std::vector<std::string> AllScripts()
    {
        std::vector<std::string> files;
        CollectScripts(kScriptsRoot, files);
        std::sort(files.begin(), files.end());
        files.erase(std::unique(files.begin(), files.end()), files.end());
        return files;
    }

    bool ReadDisk(const fs::path& p, std::string& out)
    {
        std::ifstream in(p, std::ios::binary);
        if (!in) return false;
        std::ostringstream ss;
        ss << in.rdbuf();
        out = ss.str();
        return true;
    }

    // Writes only when the content differs, so an unchanged output keeps its time stamp and the build does not recompile it.
    bool WriteIfChanged(const fs::path& p, const std::string& text)
    {
        std::string old;
        if (ReadDisk(p, old) && old == text) return true;
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        return static_cast<bool>(out);
    }
}

namespace ScriptBake
{

int BakeScripts(const std::string& outDirText)
{
    if (outDirText.empty()) { std::fprintf(stderr, "bake_scripts: no output folder\n"); return 2; }

    rs::ScriptHost host;   // a private host: the real registry and include resolver, never the runtime's shared state
    host.Engine().SetNativeAotEnabled(false);   // the compiler always compiles here, whatever modules this exe already carries
    const rscript::CompileOptions options = host.Options();
    const uint64_t profile = rscript::aot::ProfileId(options);
    const std::string fingerprint = host.Engine().RegistryFingerprint();

    const std::vector<std::string> files = AllScripts();

    struct Unit { std::string text, vfsPath, key; };
    std::vector<Unit> units;
    std::set<std::string> seen;
    int failed = 0;
    size_t duplicates = 0;
    rscript::aot::GenerateStats total;
    std::map<std::string, uint32_t> perHash;   // hex hash -> modules emitted so far

    for (const std::string& vfsPath : files)
    {
        const std::string text = FileSystemEngine::ReadFile(vfsPath);
        rscript::SourceFile src;
        src.path = vfsPath;
        src.text = text;
        rscript::CompileResult r = host.Engine().Compile(src, options);
        if (!r.ok)
        {
            std::fprintf(stderr, "bake_scripts: %s does not compile:\n%s", vfsPath.c_str(), r.FormatDiagnostics().c_str());
            ++failed;
            continue;
        }
        rscript::aot::GenerateInput in;
        in.module = r.module.get();
        in.hash = rscript::aot::HashSource(text);
        in.profileId = profile;
        in.fingerprint = fingerprint;
        in.origin = vfsPath;
        in.rootPath = vfsPath;
        in.sourceText = text;
        in.includes = r.includes;
        in.nativeBodies = true;
        in.registry = &host.Engine().Registry();
        // the same text with the same includes is one module, however many files hold it
        std::string key = rscript::aot::ToHex(in.hash);
        for (const auto& inc : in.includes)
            key += "|" + inc.request.name + (inc.request.angled ? "<" : "\"") + (inc.request.includingPath == vfsPath ? std::string("@root") : inc.request.includingPath) + ">" + inc.resolvedPath + ":" + std::to_string(inc.hash);
        if (!seen.insert(key).second) { ++duplicates; continue; }
        const std::string hex = rscript::aot::ToHex(in.hash);
        in.symbol = "rsaot_" + hex + "_" + std::to_string(perHash[hex]++);
        rscript::aot::GenerateStats st;
        Unit u;
        u.text = rscript::aot::GenerateModuleSource(in, &st);
        u.vfsPath = vfsPath;
        u.key = in.symbol;
        total.functions += st.functions;
        total.nativeFunctions += st.nativeFunctions;
        total.nativeInstructions += st.nativeInstructions;
        total.steppedInstructions += st.steppedInstructions;
        units.push_back(std::move(u));
    }
    if (failed)
    {
        std::fprintf(stderr, "bake_scripts: %d script(s) failed to compile; nothing was written\n", failed);
        return 1;
    }

    std::error_code ec;
    const fs::path outDir = fs::absolute(fs::path(outDirText), ec);
    fs::create_directories(outDir, ec);
    if (ec) { std::fprintf(stderr, "bake_scripts: cannot create %s\n", outDir.string().c_str()); return 2; }

    std::vector<std::string> chunkTexts;
    std::string index = "# rscript_aotc index: <hash> <chunk file> <symbol> <script>\n# fingerprint " + fingerprint + "\n";
    {
        std::string cur;
        size_t curBytes = 0;
        auto flush = [&]() {
            if (cur.empty()) return;
            chunkTexts.push_back(rscript::aot::GeneratePreamble() + cur + rscript::aot::GenerateEpilogue());
            cur.clear();
            curBytes = 0;
        };
        for (const Unit& u : units)
        {
            if (curBytes > 0 && curBytes + u.text.size() > kChunkBytes) flush();
            char name[96];
            std::snprintf(name, sizeof name, "rscript_aot_%03zu.cpp", chunkTexts.size());
            index += u.key.substr(6, 32) + " " + name + " " + u.key + " " + u.vfsPath + "\n";
            cur += u.text;
            curBytes += u.text.size();
        }
        flush();
        if (chunkTexts.empty()) chunkTexts.push_back(rscript::aot::GeneratePreamble() + "// no scripts were found under the scripts folder\n" + rscript::aot::GenerateEpilogue());
    }
    std::set<std::string> written;
    for (size_t i = 0; i < chunkTexts.size(); ++i)
    {
        char name[96];
        std::snprintf(name, sizeof name, "rscript_aot_%03zu.cpp", i);
        if (!WriteIfChanged(outDir / name, chunkTexts[i])) { std::fprintf(stderr, "bake_scripts: cannot write %s\n", (outDir / name).string().c_str()); return 2; }
        written.insert(name);
    }
    if (!WriteIfChanged(outDir / "rscript_aot_index.txt", index)) { std::fprintf(stderr, "bake_scripts: cannot write the index\n"); return 2; }
    for (const auto& e : fs::directory_iterator(outDir, ec))   // a chunk of an earlier run that is not needed any more
    {
        const std::string n = e.path().filename().string();
        if (n.rfind("rscript_aot_", 0) == 0 && EndsWithNoCase(n, ".cpp") && !written.count(n)) fs::remove(e.path(), ec);
    }

    // the API the generated code was compiled against (for the offline generator and for diffing across platforms)
    const std::string api = rscript::MergeApiJson(rs::Registry::Get().DumpApiJson(), host.Engine().ExportManifest());
    if (!WriteIfChanged(outDir / "script_api.json", api)) { std::fprintf(stderr, "bake_scripts: cannot write script_api.json\n"); return 2; }

    std::printf("bake_scripts: %zu script(s) -> %zu module(s) in %zu file(s); %zu duplicate(s), %d failed; fingerprint %s\n", files.size(), units.size(), chunkTexts.size(), duplicates, failed, fingerprint.c_str());
    std::printf("bake_scripts: %u of %u function(s) native, %u instruction(s) translated, %u stepped\n", total.nativeFunctions, total.functions, total.nativeInstructions, total.steppedInstructions);
    std::fflush(stdout);
    return 0;
}

int Report()
{
    rs::ScriptHost& host = rs::ScriptHost::Shared();
    const rscript::aot::Stats before = rscript::aot::GetStats();
    const std::vector<std::string> files = AllScripts();
    int failed = 0;
    for (const std::string& vfsPath : files)
    {
        std::string errors;
        if (!host.Compile(FileSystemEngine::ReadFile(vfsPath), vfsPath, &errors))
        {
            std::fprintf(stderr, "script_aot_report: %s does not compile:\n%s", vfsPath.c_str(), errors.c_str());
            ++failed;
        }
    }
    const rscript::aot::Stats after = rscript::aot::GetStats();
    const unsigned long long hits = after.hits - before.hits, missing = after.misses - before.misses, stale = after.stale - before.stale;
    const size_t modules = rscript::aot::RegisteredModuleCount();
    std::printf("%zu scripts: %llu served from Native AOT, %llu missing, %llu stale (%zu modules registered)\n", files.size(), hits, missing, stale, modules);
    std::fflush(stdout);
    if (failed) return 1;
    return (modules > 0 && (missing > 0 || stale > 0)) ? 1 : 0;
}

}

#endif // ENGINE_RSCRIPT_AOT
