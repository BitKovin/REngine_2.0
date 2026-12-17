// rscript_aot.cpp - Native AOT runtime: source normalization and hashing, the table of generated modules, and the lookup Engine::Compile does.
#include "../rscript_aot.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>

#define XXH_INLINE_ALL
#include "../xxhash.h"

namespace rscript {

// Friend of Engine (see rscript.h): the only way the AOT lookup reaches the engine's private logging state.
struct AotAccess {
    static void Log(const Engine& e, LogSeverity s, const std::string& m) { e.Log(s, m); }
    static std::set<std::string>& Warned(const Engine& e) { return e.aotWarned_; }
};

namespace aot {

// ---- normalization and hashing -------------------------------------------------------------------------------------------------------------
namespace {
bool NeedsNormalizing(std::string_view t) {
    if (t.size() >= 3 && static_cast<unsigned char>(t[0]) == 0xEF && static_cast<unsigned char>(t[1]) == 0xBB && static_cast<unsigned char>(t[2]) == 0xBF) return true;
    return t.find('\r') != std::string_view::npos;
}
Hash128 HashBytes128(const void* data, size_t size) {
    const XXH128_hash_t h = XXH3_128bits(data, size);
    Hash128 r;
    r.lo = h.low64;
    r.hi = h.high64;
    return r;
}
}  // namespace

std::string NormalizeSource(std::string_view text) {
    size_t i = 0;
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF && static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF) i = 3;
    std::string out;
    out.reserve(text.size() - i);
    for (; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '\r') {
            out += '\n';
            if (i + 1 < text.size() && text[i + 1] == '\n') ++i;   // CRLF is one line break
        } else {
            out += c;
        }
    }
    return out;
}

Hash128 HashSource(std::string_view text) {
    if (!NeedsNormalizing(text)) return HashBytes128(text.data(), text.size());
    const std::string n = NormalizeSource(text);
    return HashBytes128(n.data(), n.size());
}

std::string ToHex(Hash128 h) {
    static const char digits[] = "0123456789abcdef";
    std::string s(32, '0');
    for (int i = 0; i < 16; ++i) {
        s[static_cast<size_t>(i)] = digits[(h.hi >> (60 - 4 * i)) & 0xF];
        s[static_cast<size_t>(16 + i)] = digits[(h.lo >> (60 - 4 * i)) & 0xF];
    }
    return s;
}

bool FromHex(std::string_view text, Hash128& out) {
    if (text.size() != 32) return false;
    uint64_t v[2] = {0, 0};
    for (size_t i = 0; i < 32; ++i) {
        const char c = text[i];
        unsigned d;
        if (c >= '0' && c <= '9') d = static_cast<unsigned>(c - '0');
        else if (c >= 'a' && c <= 'f') d = static_cast<unsigned>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') d = static_cast<unsigned>(c - 'A' + 10);
        else return false;
        v[i / 16] = (v[i / 16] << 4) | d;
    }
    out.hi = v[0];
    out.lo = v[1];
    return true;
}

uint64_t ProfileId(const CompileOptions& o) {
    uint64_t h = 0xcbf29ce484222325ull;
    auto mix = [&](const void* p, size_t n) { h = rscript::HashBytes(p, n, h); };
    auto mixStr = [&](const std::string& s) { const uint64_t n = s.size(); mix(&n, sizeof n); mix(s.data(), s.size()); };
    const uint32_t fmt = kBytecodeFormatVersion, abi = kAotAbi;
    mix(&fmt, sizeof fmt);
    mix(&abi, sizeof abi);
    mixStr(o.moduleId);
    mix(&o.scriptStateVersion, sizeof o.scriptStateVersion);
    const uint8_t dbg = o.debug ? 1 : 0;
    mix(&dbg, 1);
    const int32_t opt = o.optLevel;
    mix(&opt, sizeof opt);
    for (const auto& d : o.defines) { mixStr(d.first); mixStr(d.second); }
    return h;
}

// ---- the table -----------------------------------------------------------------------------------------------------------------------------
namespace {
std::atomic<uint64_t> g_hits{0}, g_misses{0}, g_stale{0};
struct Table {
    std::map<Hash128, std::vector<const ModuleDesc*>> byHash;
    size_t count = 0;
};
Table& GetTable() {
    static Table t;
    return t;
}
}  // namespace

void RegisterModule(const ModuleDesc& desc) {
    Table& t = GetTable();
    Hash128 h;
    h.lo = desc.hashLo;
    h.hi = desc.hashHi;
    t.byHash[h].push_back(&desc);
    ++t.count;
}
size_t RegisteredModuleCount() { return GetTable().count; }
Stats GetStats() {
    Stats s;
    s.hits = g_hits.load();
    s.misses = g_misses.load();
    s.stale = g_stale.load();
    ReadNativeCounters(s.nativeEntries, s.steppedOps);
    return s;
}
void ClearRegisteredModulesForTests() {
    GetTable().byHash.clear();
    GetTable().count = 0;
}
namespace {
std::vector<Table>& Saved() {
    static std::vector<Table> s;
    return s;
}
}  // namespace
void PushEmptyTableForTests() {
    Saved().push_back(std::move(GetTable()));
    GetTable() = Table();
}
void PopTableForTests() {
    if (Saved().empty()) return;
    GetTable() = std::move(Saved().back());
    Saved().pop_back();
}

// ---- lookup (called by Engine::Compile) --------------------------------------------------------------------------------------------------
namespace {
void (*g_strictHandler)(const std::string&) = nullptr;
}
void SetStrictFailureHandlerForTests(void (*handler)(const std::string&)) { g_strictHandler = handler; }

namespace detail {
namespace {

// Logs once per script and reason; in strict mode also asserts. `miss` = no entry at all, otherwise an entry exists but is unusable.
void Report(Engine& engine, const std::string& path, Hash128 hash, bool miss, const std::string& reason) {
    ++(miss ? g_misses : g_stale);
    if (std::getenv("RSCRIPT_AOT_TRACE")) std::fprintf(stderr, "[aot trace] %s '%s' %s\n", miss ? "no entry for" : "stale:", path.c_str(), reason.c_str());
    const std::string key = path + "|" + reason;
    const bool strict = engine.NativeAotStrict();
    std::string msg = std::string("Native AOT: ") + (miss ? "no precompiled module for '" : "the precompiled module for '") + path + "' (hash " + ToHex(hash) + ")" +
                      (miss ? "" : " is stale: " + reason) + "; compiling it from source instead" +
                      (miss ? ". The script is new or was edited since the AOT code was generated: rebuild the AOT target." : ".");
    static std::mutex warnMutex;
    bool first;
    {
        std::lock_guard<std::mutex> lock(warnMutex);
        first = AotAccess::Warned(engine).insert(key).second;
    }
    if (strict || first) AotAccess::Log(engine, strict ? LogSeverity::Error : LogSeverity::Warning, msg);
    if (strict) {
        if (g_strictHandler) g_strictHandler(msg);
        else assert(false && "Native AOT strict mode: a script was not served from the Native AOT table");
    }
}

// The includes of the entry must resolve to the same files with the same text through the host's resolver (the path used for the
// root file may differ from generation time: relative includes are asked again from the run time path).
bool IncludesMatch(const ModuleDesc& d, const SourceFile& root, const CompileOptions& options, std::vector<IncludeRecord>& records, std::string& why) {
    for (uint32_t i = 0; i < d.numIncludes; ++i) {
        const IncludeDesc& inc = d.includes[i];
        if (!options.resolver) { why = "the script includes '" + std::string(inc.name) + "' and no include resolver was given"; return false; }
        IncludeRecord rec;
        rec.request.name = inc.name;
        rec.request.angled = inc.angled != 0;
        rec.request.includingPath = inc.fromRoot ? root.path : std::string(inc.includingPath);
        SourceFile found;
        std::vector<std::string> attempted;
        if (!options.resolver->Resolve(rec.request, found, attempted)) { why = "include '" + std::string(inc.name) + "' cannot be found any more"; return false; }
        if (found.path != inc.resolvedPath) { why = "include '" + std::string(inc.name) + "' resolves to '" + found.path + "' instead of '" + inc.resolvedPath + "'"; return false; }
        rec.resolvedPath = found.path;
        rec.hash = HashString(found.text);
        if (rec.hash != inc.hash) { why = "include '" + found.path + "' changed"; return false; }
        records.push_back(std::move(rec));
    }
    return true;
}

}  // namespace

bool TryServe(Engine& engine, const SourceFile& root, const CompileOptions& options, CompileResult& out) {
    if (!engine.NativeAotEnabled()) return false;
    Table& table = GetTable();
    if (table.count == 0) return false;   // the program has no AOT code: nothing to warn about
    const Hash128 hash = HashSource(root.text);
    const auto it = table.byHash.find(hash);
    if (it == table.byHash.end()) {
        Report(engine, root.path, hash, true, std::string());
        return false;
    }
    const uint64_t profile = ProfileId(options);
    const std::string fingerprint = engine.RegistryFingerprint();
    std::string reason;
    for (const ModuleDesc* d : it->second) {
        if (d->abi != kAotAbi || d->formatVersion != kBytecodeFormatVersion) { reason = "it was generated by a different rscript version"; continue; }
        if (d->profileId != profile) { reason = "it was generated with different compile options (module id, state version, debug, optimisation level or defines)"; continue; }
        if (fingerprint != d->fingerprint) { reason = "the native API or the builtin libraries changed since it was generated (registry fingerprint " + std::string(d->fingerprint) + " -> " + fingerprint + ")"; continue; }
        std::vector<IncludeRecord> records;
        std::string why;
        if (!IncludesMatch(*d, root, options, records, why)) { reason = why; continue; }
        auto mod = std::make_shared<Module>();
        std::vector<Diagnostic> errs;
        if (!DeserializeModule(d->blob, d->blobSize, *mod, errs)) { reason = "its data is invalid: " + (errs.empty() ? std::string("unknown error") : errs[0].message); continue; }
#ifndef NDEBUG
        if (!VerifyModule(*mod, errs)) { reason = "its data does not verify: " + (errs.empty() ? std::string("unknown error") : errs[0].message); continue; }
#endif
        if (d->rootFileIndex < mod->files.size()) mod->files[d->rootFileIndex] = root.path;
        uint64_t sh = HashString(root.text);
        for (const IncludeRecord& r : records) sh = HashBytes(&r.hash, sizeof r.hash, sh);
        mod->sourceHash = sh;
        mod->dependencies.clear();
        Dependency self;
        self.path = root.path;
        self.hash = HashString(root.text);
        mod->dependencies.push_back(self);
        for (const IncludeRecord& r : records) {
            bool seen = false;
            for (const Dependency& e : mod->dependencies) if (e.path == r.resolvedPath) { seen = true; break; }
            if (!seen) { Dependency dep; dep.path = r.resolvedPath; dep.hash = r.hash; mod->dependencies.push_back(dep); }
        }
        for (uint32_t i = 0; i < d->numBodies; ++i) {
            const NativeBodyDesc& b = d->bodies[i];
            if (b.function < mod->functions.size()) {
                mod->functions[b.function].nativeBody = reinterpret_cast<void (*)()>(b.fn);
                mod->functions[b.function].nativeOnWorkers = b.onWorkers != 0;
            }
        }
        out.dependencies = mod->dependencies;
        out.includes = std::move(records);
        out.module = std::move(mod);
        out.ok = true;
        out.nativeAot = true;
        ++g_hits;
        return true;
    }
    Report(engine, root.path, hash, false, reason);
    return false;
}

}  // namespace detail
}  // namespace aot
}  // namespace rscript
