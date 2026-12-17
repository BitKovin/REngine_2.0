# Bake

Two bakes, each started by its own launch flag. The game exe itself does the baking (same exe: build, bake, build).
Outputs live in `Build/<Game>/Bake/` and are not committed. PGO is deferred.

| Flag | What it does | Output |
|---|---|---|
| `--bake_scripts=<dir>` | Compiles every `GameData/scripts/**/*.rscript` with the live script engine and writes rscript Native AOT C++ sources. Exit 0 ok, 1 a script does not compile (nothing written), 2 bad arguments / I/O error. | `Bake/scripts/rscript_aot_NNN.cpp`, `rscript_aot_index.txt`, `script_api.json` |
| `--bake_map_files=<dir> --map <file>` | Opens the map the way the game does, records every `GameData/` file read or written from process start, and after 1 s of level game time writes the list and exits 0. | `Bake/maps/<map>.files.txt` (sorted, one path per line) |
| `--script_aot_report` | Compiles every script through the runtime host and prints `<n> scripts: <h> served from Native AOT, <m> missing, <s> stale (<k> modules registered)`. Exit 1 when the build has AOT modules and a script is missing or stale. | stdout |

`--bake_scripts` and `--bake_map_files` cannot be combined, `--bake_map_files` needs `--map`, empty values are errors (exit 2).
Always pass `-headless` for automated runs.

`Bake/work/GameData` is the unpacked copy of the game's GameData (`BuildScripts/finalize_gamedata.py <GameData> <dest> --unpack-only`: the
`.ignoreFiles` / `.ignoreFolder` rules and zip unpacking, no GLB optimisation, compression or manifest). Both bakes run with that folder's
parent (`Bake/work`) as the working directory.

## Scripts: CMake workflow

Configure with `-DENGINE_RSCRIPT_AOT=ON` (default OFF; with OFF nothing changes). `ENGINE_BAKE_DIR` overrides the bake folder.

```
ninja          # builds the game, no generated sources yet
ninja bake     # unpacks GameData into Bake/work, runs the exe with --bake_scripts=Bake/scripts
ninja          # re-globs Bake/scripts/rscript_aot_*.cpp, compiles them, links
```

The `bake` target exists only for native (non cross-compiling) builds; other platforms link the generated files when they are present.
The generated files are shared by every platform, so the registered script API must not differ per platform or configuration: a
different API changes the registry fingerprint and the other platforms would find stale AOT entries (their scripts compile from text
as before, they only lose the speed).

## Map manifests

Games open the map themselves (`--map <file>` loads `GameData/maps/<file>`). The engine keeps a read log in `FileSystemEngine`
(started in `EngineMain::Init`, before any file system exists, so nothing is missed); every successful `ReadFile` / `ReadFileBinary`
/ `WriteFile` / `WriteFileBinary` below `GameData/` is recorded once (a nav cache the level builds at load counts as its file). The
manifest therefore lists the files read or written from process start to 1 s of level game time. That is everything the level needs
because the engine loads only at loading time. All file reads go through `FileSystemEngine`.

## Build orchestrator

`build-targets.json` gets an optional section (default disabled):

```json
"Bake": { "Enabled": false, "Target": "windows", "MapTimeoutSeconds": 20 }
```

When enabled, every target gets `-DENGINE_RSCRIPT_AOT=ON` and the run is:

1. GameData finalize-once pre-step (as before)
2. build the bake target (`Bake.Target`, must be a Windows target) first, before every other target
3. unpack the work copy (`finalize_gamedata.py ... --unpack-only`)
4. `<Game>.exe -headless --bake_scripts=Build/<Game>/Bake/scripts` in `Bake/work` (failure fails the run)
5. for each `*.bsp` in `Bake/work/GameData/maps` (names in `maps/.ignoreFiles` are not in the work copy): `-headless --map=<file> --bake_map_files=Build/<Game>/Bake/maps`, killed after `MapTimeoutSeconds`; failures (timeout, non-zero exit, no manifest) are recorded and the next map runs
6. if a file in `Bake/scripts` changed in step 4 (content hashes), build the bake target again
7. build the remaining targets
8. the run fails at the end when a map failed; the failed maps are listed

Log: `BuildLogs/bake.log` (the rebuild is `<target>-rebuild.log`); `bake` appears in the console summary and `summary.json`.
`--dry-run` prints the bake steps without running them.

## Rules

- A missing or stale bake output never breaks the game, it only costs speed: a script without a matching AOT module compiles from text
  (a warning is logged), a file not listed in a manifest is read when needed.
- Bake outputs are deterministic and written only when their content changed, so an unchanged bake does not recompile anything.
- The scripts bake ignores the AOT modules already in the exe (it always compiles).
- Runtime and bake use the same compile options (`ScriptHost::Options()`) and the same VFS path (`GameData/scripts/...`), so relative
  `#include`s resolve the same way.

Note on arguments: `--map x.bsp` and `--map=x.bsp` are the same; a bare value belongs to the option token right before it
(`EngineMain::ParseCommands`). The orchestrator writes `--map=<file>`.
