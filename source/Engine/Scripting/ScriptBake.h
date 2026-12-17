// ScriptBake - the "scripts" bake of the rscript Native AOT (Docs/BAKE.md). Only compiled with -DENGINE_RSCRIPT_AOT=ON.
#pragma once

#if defined(ENGINE_RSCRIPT_AOT)

#include <string>

namespace ScriptBake
{
    // --bake_scripts=<dir>: compiles every GameData/scripts/**/*.rscript with the live script engine and writes the generated C++ sources
    // (rscript_aot_NNN.cpp, rscript_aot_index.txt) and script_api.json into the absolute folder `outDir`. Files are written only when their
    // content changed. Returns 0 on success, 1 when a script does not compile (nothing is written then), 2 on an I/O error.
    int BakeScripts(const std::string& outDir);

    // --script_aot_report: compiles every script through the runtime host (Native AOT enabled) and prints how many were served from the
    // AOT table. Returns 1 when the build has AOT modules and some script is missing or stale, else 0.
    int Report();
}

#endif // ENGINE_RSCRIPT_AOT
