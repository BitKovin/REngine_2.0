// rscript_aotc_corpus.cpp - test aid for Native AOT: with -DRSCRIPT_AOT_CORPUS every script the engine compiles is also turned into generated
// Native AOT code and written, when the process exits, to the folder named by the environment variable RSCRIPT_AOT_CORPUS_OUT
// (corpus_000.cpp, corpus_001.cpp, ...). Linking those files into the same program and running it again makes every Compile that finds
// its script in the table use the precompiled module and its native bodies: the whole test suite then runs against native code
// (see `make aot-diff`). Without the macro this file is empty.
#include "rscript_aotc.h"

#ifdef RSCRIPT_AOT_CORPUS
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <set>

namespace rscript::aot::detail {
namespace {

struct Corpus {
    std::mutex mutex;
    std::set<std::string> seen;
    std::vector<std::string> units;
    size_t scripts = 0, nativeFunctions = 0, functions = 0, translated = 0, stepped = 0;

    ~Corpus() {
        const char* dir = std::getenv("RSCRIPT_AOT_CORPUS_OUT");
        if (!dir || !*dir || units.empty()) return;
        size_t index = 0, i = 0;
        while (i < units.size()) {
            std::string text = GeneratePreamble();
            size_t bytes = 0;
            for (; i < units.size() && (bytes == 0 || bytes < 400 * 1024); ++i) { text += units[i]; bytes += units[i].size(); }
            text += GenerateEpilogue();
            char name[64];
            std::snprintf(name, sizeof name, "/corpus_%03zu.cpp", index++);
            std::ofstream out(std::string(dir) + name, std::ios::binary | std::ios::trunc);
            out << text;
        }
        std::fprintf(stderr, "[aot corpus] %zu scripts in %zu files; %zu of %zu functions native, %zu instructions translated, %zu stepped\n", scripts, index, nativeFunctions, functions, translated, stepped);
    }
};
Corpus& TheCorpus() {
    static Corpus c;
    return c;
}

}  // namespace

void CorpusRecord(Engine& engine, const SourceFile& root, const CompileOptions& options, const CompileResult& res) {
    if (!res.ok || res.nativeAot || !res.module || !res.diagnostics.empty()) return;   // scripts with warnings are not served from the table
    const char* dir = std::getenv("RSCRIPT_AOT_CORPUS_OUT");
    if (!dir || !*dir) return;
    Corpus& c = TheCorpus();
    GenerateInput in;
    in.module = res.module.get();
    in.hash = HashSource(root.text);
    in.profileId = ProfileId(options);
    in.fingerprint = engine.RegistryFingerprint();
    in.origin = root.path;
    in.rootPath = root.path;
    in.sourceText = root.text;
    in.includes = res.includes;
    in.registry = &engine.Registry();
    std::string key = ToHex(in.hash) + "|" + std::to_string(in.profileId) + "|" + in.fingerprint;
    for (const auto& inc : in.includes)
        key += "|" + inc.request.name + (inc.request.angled ? "<" : "\"") + (inc.request.includingPath == root.path ? std::string("@root") : inc.request.includingPath) + ">" + inc.resolvedPath + ":" + std::to_string(inc.hash);
    std::lock_guard<std::mutex> lock(c.mutex);
    if (!c.seen.insert(key).second) return;
    in.symbol = "rsaot_c" + std::to_string(c.units.size());
    GenerateStats st;
    c.units.push_back(GenerateModuleSource(in, &st));
    ++c.scripts;
    c.functions += st.functions;
    c.nativeFunctions += st.nativeFunctions;
    c.translated += st.nativeInstructions;
    c.stepped += st.steppedInstructions;
}

}  // namespace rscript::aot::detail
#endif
