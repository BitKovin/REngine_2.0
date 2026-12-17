// rscript_aot.h - Native AOT: scripts compiled ahead of time into the executable.
//
// The offline tool (tools/rscript_aotc.cpp) compiles every .rscript of a folder and writes C++ files. Each file holds, per script, the compiled
// module as data and the script's functions as native C++ bodies, plus one registration:
//
//     RS_NATIVEAOT_REGISTER_MODULE(rsaot_0123..._0);
//
// Link those files into the executable. At run time rscript::Engine::Compile hashes the script text (XXH3-128 of the text with the BOM and the
// line endings normalized) and looks the hash up here. A hit whose compile options, registry fingerprint and includes still match returns
// the precompiled module without running the compiler; its functions run as native code. Anything else (no entry, a stale entry) falls
// back to the compiler, logs a warning through Engine::SetLogCallback, and asserts when Engine::SetNativeAotStrict(true) was called.
// A program that registers no module never pays for any of this.
//
// This is the game's side of Native AOT: part of the engine library (src/rscript_aot.cpp, src/rscript_aot_rt.cpp). The generator that writes the
// C++ is a separate piece of code (aotc/) used by the tool on the build machine; a game neither compiles nor links it.
#pragma once

#include "rscript.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rscript::aot {

// Bump when the contract between generated code and the runtime changes (descriptor layout, native body interface).
constexpr uint32_t kAotAbi = 3;

// ---- hashing ----------------------------------------------------------------------------------------------------------------------------
struct Hash128 {
    uint64_t lo = 0, hi = 0;
    bool operator==(const Hash128& o) const { return lo == o.lo && hi == o.hi; }
    bool operator!=(const Hash128& o) const { return !(*this == o); }
    bool operator<(const Hash128& o) const { return hi != o.hi ? hi < o.hi : lo < o.lo; }
};
// Source text as it is hashed: a leading UTF-8 byte order mark removed, CRLF and lone CR turned into LF. Nothing else changes (not the
// whitespace, not the comments), so scripts that read the same on every platform hash the same whatever the platform's line endings
// or editor did to the file, and any real edit changes the hash.
std::string NormalizeSource(std::string_view text);
// XXH3-128 (one-shot) of NormalizeSource(text); allocates only when the text has a BOM or a CR.
Hash128 HashSource(std::string_view text);
std::string ToHex(Hash128 h);          // 32 lower-case digits, hi first
bool FromHex(std::string_view text, Hash128& out);

// Identity of everything in CompileOptions (and the bytecode format) that changes the module a script compiles to: module id, script
// state version, debug, optimisation level, defines, bytecode format version and kAotAbi.
uint64_t ProfileId(const CompileOptions& options);

// ---- data written by the generator --------------------------------------------------------------------------------------------------------
// One include the script resolved through the host's resolver when the module was generated (see IncludeRecord).
struct IncludeDesc {
    const char* name;
    const char* includingPath;     // ignored when fromRoot: the root path of the run time compile is used
    const char* resolvedPath;
    uint64_t hash;                 // Dependency::hash of the included text
    uint8_t angled;
    uint8_t fromRoot;              // requested by the root file itself
};

// Interface between native function bodies and the VM (rscript_aot_rt.h). Declared here so a descriptor can carry them.
struct Env;
using NativeBodyFn = RunStatus (*)(Env&);
struct NativeBodyDesc {
    uint32_t function;             // index into Module::functions
    NativeBodyFn fn;
    uint8_t onWorkers;             // 1: the function and everything it calls stays off the owner thread's state, so it also runs natively on workers
};

struct ModuleDesc {
    uint32_t abi;                  // kAotAbi at generation
    uint32_t formatVersion;        // kBytecodeFormatVersion at generation
    uint64_t hashLo, hashHi;       // Hash128 of the root text
    uint64_t profileId;
    const char* fingerprint;       // Engine::RegistryFingerprint() the module was compiled against
    const char* origin;            // the script's file when generated (messages only)
    const char* rootPath;          // path the root was compiled under (relative includes resolve from it)
    uint32_t rootFileIndex;        // Module::files index of the root file: set to the run time path on a hit
    const uint8_t* blob;           // SerializeModule output
    uint32_t blobSize;
    const IncludeDesc* includes;
    uint32_t numIncludes;
    const NativeBodyDesc* bodies;  // native C++ bodies of functions of the module
    uint32_t numBodies;
};

// Called by RS_NATIVEAOT_REGISTER_MODULE during static initialisation (any order, any thread before main). The descriptor must outlive the program.
void RegisterModule(const ModuleDesc& desc);
struct Registrar {
    explicit Registrar(const ModuleDesc& desc) { RegisterModule(desc); }
};
// Number of registered modules (tests, diagnostics).
size_t RegisteredModuleCount();
// What Engine::Compile did with the table since the program started (all engines, all threads): scripts served from it, scripts it had no
// entry for, entries that existed but were stale.
struct Stats {
    uint64_t hits = 0, misses = 0, stale = 0;
    uint64_t nativeEntries = 0;   // native bodies entered by the interpreter or by another native body (only counted when built with -DRSCRIPT_AOT_STATS)
    uint64_t steppedOps = 0;      // instructions native bodies ran through aot::Step (same condition)
};
Stats GetStats();
void ReadNativeCounters(uint64_t& entries, uint64_t& steps);   // rscript_vm.cpp
// Test hooks (never used by generated code): forget every registration; replace what strict mode does when a script is not served from the
// table (default: assert). The handler receives the message the engine just logged as an error.
void ClearRegisteredModulesForTests();
// Hides the registered modules behind an empty table until the matching Pop (nesting allowed): tests of the table itself must not
// destroy the registrations that a Native AOT test run is using.
void PushEmptyTableForTests();
void PopTableForTests();
void SetStrictFailureHandlerForTests(void (*handler)(const std::string& message));

// Lookup done by Engine::Compile: true when `out` was filled from the table (module, dependencies, includes). Logs and asserts as the
// header comment says when a non-empty table cannot serve the script.
namespace detail {
bool TryServe(Engine& engine, const SourceFile& root, const CompileOptions& options, CompileResult& out);
#ifdef RSCRIPT_AOT_CORPUS
void CorpusRecord(Engine& engine, const SourceFile& root, const CompileOptions& options, const CompileResult& res);   // test aid, see rscript_aot_corpus.cpp
#endif
}

}  // namespace rscript::aot

#define RS_NATIVEAOT_CAT2_(a, b) a##b
#define RS_NATIVEAOT_CAT_(a, b) RS_NATIVEAOT_CAT2_(a, b)
// Registers one generated module. Use at namespace scope in a source file that is part of the executable (not of a static library whose
// object file nothing references: the linker would drop it).
#define RS_NATIVEAOT_REGISTER_MODULE(DESC) \
    static const ::rscript::aot::Registrar RS_NATIVEAOT_CAT_(rsNativeAotRegistrar_, __COUNTER__)(DESC)
