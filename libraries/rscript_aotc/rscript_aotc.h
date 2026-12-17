// rscript_aotc.h - the Native AOT generator: compiled script modules -> C++ source. Used by the offline tool (tools/rscript_aotc.cpp), the benchmark
// and the tests; NOT part of a game. Compile aotc/rscript_aotc_*.cpp, or the single file aotc/rscript_aotc_all.cpp, next to the engine
// library (src/rscript_all.cpp), which never contains any of this. How it works: docs/NATIVE_AOT.md.
#pragma once

#include "../rscript.h"
#include "../rscript_aot.h"

#include <string>
#include <vector>

namespace rscript::aot {

struct GenerateInput {
    const Module* module = nullptr;            // compiled with the options below and the registry fingerprint below
    Hash128 hash;                              // HashSource of the root text
    uint64_t profileId = 0;
    std::string fingerprint;
    std::string origin;                        // for the comment above the module and messages
    std::string rootPath;
    std::string sourceText;                    // the root text: its lines are quoted next to the generated code
    std::vector<IncludeRecord> includes;
    std::string symbol;                        // C++ identifier prefix, unique per module in the program (e.g. "rsaot_<hash>_0")
    bool nativeBodies = true;                  // emit native C++ for the functions that support it
    const NativeRegistry* registry = nullptr;  // the registry the module was compiled against (effects of the natives); null = assume the worst
};
struct GenerateStats {
    uint32_t functions = 0;                    // functions in the module
    uint32_t nativeFunctions = 0;              // functions that got a native body
    uint32_t nativeInstructions = 0;           // instructions translated into C++
    uint32_t steppedInstructions = 0;          // instructions that call the interpreter's own handler for one step
};
// C++ text of one module (data tables, native bodies, the RS_NATIVEAOT_REGISTER_MODULE line). Needs the preamble from GeneratePreamble() once per file.
std::string GenerateModuleSource(const GenerateInput& in, GenerateStats* stats = nullptr);
std::string GeneratePreamble();   // goes at the top of every generated file
std::string GenerateEpilogue();   // ... and this at the bottom

}  // namespace rscript::aot
