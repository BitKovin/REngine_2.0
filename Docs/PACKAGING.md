# GameData packaging

Two optional features on top of the bake (`Docs/BAKE.md`). Both use the per-map file lists the bake writes
(`Build/<Game>/Bake/maps/<map>.files.txt`, every `GameData/` file a map read or wrote from process start). Both are off by default; with
neither on, `finalize_gamedata.py` behaves exactly as before.

| Feature | CMake option | `finalize_gamedata.py` | Orchestrator (`Package`) |
|---|---|---|---|
| only the used files | `GAMEDATA_USED_ONLY` | `--used-from <maps dir> --used-only` | `UsedOnly` |
| zip bundles grouped by usage (Emscripten) | `GAMEDATA_BUNDLES` | `--used-from <maps dir> --bundles-out <dir>` | `Bundles` |
| first download = this map's files | `GAMEDATA_MENU_MAP=<map>` | `--menu-map <map>` | `MenuMap` |
| merge bundles smaller than this | `GAMEDATA_BUNDLE_MIN_MB` (1) | `--bundle-min-mb` | `BundleMinMb` |

The lists must exist first: bake, then package. A missing list directory stops the script with a message.

## Only the used files

Every file no map list mentions is deleted from the finalized GameData (before the glb optimisation, so the time is not spent on it).
The lists name the files the engine really read, so this relies on the engine policy that everything loads at level load time:
a file only ever read after the first second of a level is not in the list and is not shipped.

**Everything under `GameData/shaders/` is always kept, whatever the lists say** (all platforms, `source/`, and the two tools in the folder,
about 10 MB for `shaderc.exe`). Paths are matched case-insensitively. Files a list names that the GameData does not have (ignored by `.ignoreFiles`,
or created only by the bake run) are printed as a warning and skipped.

## Bundles (Emscripten)

`finalize_gamedata.py --bundles-out <dir>` writes, from the same pruned and optimised GameData:

```
<dir>/GameData/            the base set, loose files: preloaded into the wasm data file, what the first download contains
<dir>/bundles/bundles.json  the index (below)
<dir>/bundles/<name>.<hash>.zip
```

**Base set** = the files the menu map's list names (`--menu-map`; the main menu is a map) plus all of `shaders/`. With no menu map: the files
every map reads, plus `shaders/`.

**Bundles** group the remaining used files by who needs them: files read by exactly the same set of maps go in one bundle. A bundle smaller than
`--bundle-min-mb` is merged into the other bundle that wastes the fewest downloaded bytes (the merged bundle is downloaded by every level of both),
repeated until none is small. A level therefore needs several bundles: its own, the ones shared with other levels, and the common one.
Names: the map name for one level, `a+b+c` for up to three, `common` for all, `shared_<hash>` otherwise.

Zips are deterministic (sorted entries, fixed dates, deflate) and the file name carries the first 10 hex digits of the zip's SHA-256, so an
unchanged bundle keeps its URL and the browser cache keeps working. Entries are stored as `GameData/<path>` (the same convention as the
top-level zips `finalize_gamedata.py` already makes), so the engine's `ZipVFS` can read them as they are.

### `bundles.json`

```json
{
  "version": 1,
  "root": "GameData",
  "menuMap": "mainmenu",
  "base": { "files": 940, "bytes": 88800000 },
  "bundles": [
    { "name": "common", "file": "common.1a2b3c4d5e.zip", "size": 1600000, "bytes": 3800000,
      "levels": ["lvl1", "lvl2"], "files": ["GameData/maps/lvl1.bsp", "..."] }
  ],
  "levels": {
    "lvl1": { "map": "GameData/maps/lvl1.bsp", "bundles": ["common", "lvl1"], "download": 2500000 }
  }
}
```

`size` is the zip's size in bytes, `bytes` the unpacked size, `download` the total zip size a level needs. A level whose files are all in the
base set has `"bundles": []`. Every map that has a list is a level, the menu map included.

### Build wiring

* Emscripten link: `--preload-file` takes `<web dir>/GameData` instead of the whole GameData; `bundles/` is copied next to `main.html` after the
  link. The platform side (downloading, mounting, the loading screen) lives in `emscripten_main`, the Emscripten file system and `index.html`,
  not in the packaging.
* `GAMEDATA_BUNDLES` is ignored by every other platform; `GAMEDATA_USED_ONLY` applies to all of them.
* Standalone build (no `SKIP_GAMEDATA_FINALIZE`): the web dir is `Build/<Game>/emscripten/GameData.web`, produced by a PRE_LINK step (the
  preload needs it at link time). Shared finalize (orchestrator): `Build/<Game>/GameData.web`, next to the shared `Build/<Game>/GameData`.

## Orchestrator

```json
"Package": { "UsedOnly": true, "Bundles": true, "MenuMap": "mainmenu", "BundleMinMb": 1 }
```

Needs `Bake.Enabled` and `FinalizeGameDataOnce`. The order changes, because the GameData needs the lists:

1. the bake target is built (its GameData copy finds nothing yet and is skipped),
2. the bake runs (scripts, map lists), and the bake target is rebuilt if the scripts changed,
3. the GameData is finalized once, packaged (`BuildScripts/RunGameDataFinalize.cmake` with the `-DGAMEDATA_*` options),
4. the packaged GameData is copied into the bake target's output (`gamedata-copy`, `BuildScripts/CopyGameData.cmake`),
5. the other targets are built; every target also gets the `-DGAMEDATA_*` options.

Without `Package` the GameData is finalized first, as before.

## Files

| File | |
|---|---|
| `BuildScripts/finalize_gamedata.py` | options, order of the steps |
| `BuildScripts/gamedata_package.py` | lists, prune, bundle planning and writing |
| `BuildScripts/GameDataPackage.cmake` | turns the CMake options into script arguments |
| `BuildScripts/CopyGameData.cmake` | copy of the shared GameData into a platform's folder (skips a missing source) |
