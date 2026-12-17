# Phase 9: UI preloading at level load

**Goal:** every UI file, image, font glyph, sound and model that a level can show is loaded **during the level load**, inside the `LoadAssets` step of the entity that asks for it, like meshes and textures are. Nothing is read, decoded or parsed for the first time while the game runs. The developer writes **no list of assets**, and in the normal case **no extra line at all**.

**Prerequisites:** phases 5 and 8 (committed). Read `00_CONVENTIONS.md` first. Status: **implemented 2026-12-17 (StealthAction verified; the other games carry the same lines but were not built), see section 7 for what exists and where it differs from this plan**.

## 1. The problem (checked in the code, 2026-12-17)

`UiElem::Load` (`UiBuilder.cpp:414`) only parses the document and builds the element tree. Everything else loads the first time something is measured, painted or used:

| What | Where it loads today | When the player feels it |
|---|---|---|
| layout / component / CSS files | `UiDocumentCache_Get` on the first `Load`/`Push` (`UiDocument.cpp:281`) | the first time a page opens |
| images, SVG | `UiImageAtlas::Get` decodes on the calling thread during measure/paint (`UiElemImage.cpp:29`, `UiImageAtlas.cpp:216`); an SVG is rasterised per size bucket | first frame of the page |
| CSS `url()`, `border-image`, `@font-face`, `sound-enter/exit` | when a rule first matches (hover, focus, pressed) | first hover or click |
| font faces and glyphs | `UiFontLibrary::Glyph` "generates on demand" | first time a new character is drawn (also after a language change) |
| UI sounds | `UiActions::PlaySoundPath` → `SoundManager::LoadOrGetSoundFileBuffer` (`UiActions.cpp:270`) | first click |
| `<Model>` scene models | `UiSceneModel::SetSource` + 0.5 s settle + 0.6 s warm (`UiElemSceneView.cpp`) | first time the view opens |
| pages pushed later (pause, settings tabs, rebind, save/load, tooltips, world panels) | `UiMenuStack::Push` → `UiElem::Load` | first time the player opens them |

Two consequences are worse than a hitch:

1. **Packaging drops the files.** `--bake_map_files` records every `GameData/` read from process start until 1 s of level game time, and `Docs/PACKAGING.md` says the used-only and bundle features "rely on the engine policy that everything loads at level load time". A pause page nobody opens during that second is not in any map list, so it is **not shipped** (`GAMEDATA_USED_ONLY`) and **not in the level's bundle** (Emscripten). It works in the editor and fails in the release build.
2. **Stale texture handles.** `AssetRegistry::MarkAsUsed` returns early outside a level load (`AssetRegistry.cpp:354`) and `EndLevelLoad` deletes every texture not marked (`AssetRegistry.cpp:82-130`). `UiImageAtlas` keeps the raw bgfx handle of a standalone texture (`UiImageAtlas.cpp:197-205`, `:263-269`). A standalone UI image loaded while playing is freed at the end of the next level load while the atlas still holds its handle.

How entities preload today (what this phase plugs into): `Entity::PreloadEntityType` creates a throw-away instance (constructor runs), calls `LoadAssets()`, destroys it (`Entity.cpp:53-69`; `Start()` is not called). Placed entities run `LoadAssetsIfNeeded()` in the level load loop (`Level.cpp:274-282`); entities spawned later run it from `Level::LoadAssets()` every frame (`EngineMain.cpp:640`). `PreloadEntityTypeAsync` does the same on a pool thread (`Entity.cpp:86-137`). UI creation asserts the main/game thread (`UiSystem::AssertUiThread`, `UiBuilder.cpp:334`).

## 2. Principle

**Preloading is running the real UI pipeline once, inert and off-screen, inside the level-load window.** There is no second list of "asset kinds" to keep in sync: whatever the measure/paint/use path loads lazily gets loaded, because the preload runs that same path. A new element type that loads something in `PaintContent` is covered without touching the preloader.

Three rules follow:

1. The developer names **roots** (a page), never leaves (a PNG, a sound, a font). Leaves come from the markup closure.
2. Roots come from calls the developer already makes. The engine sees them; nobody repeats them.
3. The lazy path stays as a **logged fallback** (never a crash, never a missing file at runtime) with a counter that tests can assert on.

## 3. Design

### 3.1 `UiPreload::Page(path)` (new `source/Engine/UI/Preload/UiPreload.{h,cpp}`)

Idempotent (a second call for the same path is a hash lookup). Two steps.

**Static closure** (no UI objects built). Extend `UiBuilder::CollectDependencies` (`UiBuilder.cpp:357`, already used by hot reload) into a walker that returns, for one root document:
- documents: imports, `<include>` CSS, `<Frame src>`, components by tag, snippets;
- every declaration of every rule of those sheets **in all states** (hover, focus, pressed, disabled, not just matching ones): `background-image`, `border-image-source`, `url()` values, `sound-enter`, `sound-exit`, `@font-face src`;
- `src` of `<Image>`, `<Model>` sources, `<Video>`;
- action strings (`onactivate="Push('a.xml'); PlaySound('x.wav')"`) parsed by the **same** `UiActions` parser the runtime uses. Give each action in the `UiActions.cpp` table an argument kind (`Layout`, `Sound`, `None`): `Layout` arguments recurse into `Page`, `Sound` arguments are loaded. A lint rule fails an action without a kind, so a new action cannot forget it.

**Dry run** (the real pipeline). Build an **inert** instance of the document into a private scratch viewport, run one style + layout + paint pass, destroy it. The scratch pass is the loading screen's own mini-frame (`LoadingScreenSystem.cpp:100-126`: `UiSystem::RegisterViewport`, `UpdateRootsUnder`, `FinalizeRootsUnder`, `UiFontLibrary::FlushUploads`, `UiImageAtlas::Update`) without the present. That triggers, through the normal code: font faces and the glyphs of the strings on the page (variables and `${KEY}` localisation resolved), image decode + atlas pack + upload, SVG at its real display size, `<Model>` to Visual tier plus one render into a pooled target (programs compiled, textures uploaded, so the 0.5 s + 0.6 s settle never shows).

**Inert** means: no code-behind constructor (`UiTagRegistry::FindCodeBehind` is skipped; game classes run logic and keep statics, `PlayerHudView::Latest()` is one), not registered as a root, no `onload`, no `Tick`, no events, no sound played, no focus, no variable written. Code-behind classes that load assets in C++ (the HUD silhouette PNG) are covered by 3.3, not by the dry run.

### 3.2 Who calls it: the entity's `LoadAssets` step

- `Entity::PreloadEntityType`, `Entity::LoadAssetsIfNeeded` and the async job wrap **constructor + `LoadAssets()`** in `UiPreload::Owner owner(ClassName)`.
- Every engine API that takes a layout path calls `UiPreload::NoteRequest(path)` first: `UiElem::Load/LoadNested`, `UiMenuStack::Push`, `UiHost::AddHud/AddOverlay`, `UiWorldSurface::SetContent`, `UiBilboard`, tooltips, `LoadingScreenSystem::SetLoadingScreen`, and the page registrations `KitSettingsMenu::RegisterTab(label, page)` (SlasherGame registers `ui/game_settings.xml` this way, `GameplaySettings.h:42`; 9.4 checks that it runs after `UiSystem::Init`, and defers the request until then if not). Inside an owner scope the request is recorded for that class and warmed (3.1) in that entity's `LoadAssets` step (it shows in Tracy as the entity's `LoadAssets` zone, and in the loading-screen progress as today). Outside a scope it only counts (3.7).
- The level load loop already calls this for every placed entity (`Level.cpp:281`), so a level pays only for the UI of the entity types it contains. A level without NPCs does not warm the NPC status widget.
- Page-path settings become preloading values. `UiMenus::PauseMenu`, `ConfirmChangesPage` and the other page variables get a small type whose `operator=(const std::string&)` calls `UiPreload::Page` and which converts back to `std::string`. **Game code stays `UiMenus::PauseMenu = "ui/kit/pages/pause.xml";`** (`GameStart.cpp:425`) and is preloaded the moment it runs.
- Engine-owned UI (the kit pages, `focus_pointer.xml` at `EngineMain.cpp:608`, `KitPages.cpp:30-35,139-141`, the world-surface plane model `UiWorldSurface.cpp:59`) is preloaded **once** as constant assets (`AssetRegistry::LoadingConstantAssets`), before the first level, by a single `UiKit::Preload()`. Games do nothing for it.

### 3.3 Warm frame for UI that is built during the load

UI that entities build in a constructor or `Start()` (HUD, billboards, world panels) is *built* at level load but first *painted* after the loading screen closes, so its images, glyphs and fonts decode in the first gameplay frames. Before `LoadingScreenSystem::Update(1)` (`Level.cpp:344`) run `UiSystem::WarmFrame()`: the 3.1 scratch pass, over the live roots, with no input and no present. This is what covers code-behind classes (they are real instances here, not inert ones). The same pass calls `PreloadAssets()` over the live **native** element tree (3.9).

### 3.4 What survives the level change

- Everything goes through the normal loaders **inside the level-load window**, so `FileSystemEngine`'s read log sees the files (the bake lists and the bundles become correct with **no packaging change**) and `AssetRegistry::MarkAsUsed` sees registry-owned assets.
- Fix the stale handle: `UiImageAtlas` standalone entries stop caching the raw handle across level loads; they re-ask the registry during each level load (or the asset is marked constant). `UiSceneModel` does the same for its mesh.
- Fonts: glyphs are SDF at one base size (`UiFontLibrary::kBaseSize`), so preloading is per face and codepoint, not per size. Preload = faces + codepoints of the page strings + Basic Latin + the codepoints of the current language's string table. A language change re-runs the string-table part.
- Hot reload and Studio: `UiDocumentCache_Invalidate` drops the document's preload record and re-runs `Page` (development only), so an edited page does not lazy-load.

### 3.5 Threading

UI objects are main/game thread only. `PreloadEntityTypeAsync` runs the constructor and `LoadAssets` on a pool thread, so `UiPreload` called off the main thread **queues** the root. A main-thread queue drains with a per-frame time budget (the pattern of `AssetRegistry::ProcessPendingUploads(msBudget)`); CPU-only parts (file read, XML parse, image decode, glyph raster) may run on the worker and hand the atlas/GPU part to the main thread through `AssetRegistry::EnqueuePendingUpload`. During a level load everything runs inline on the main thread.

### 3.6 All file access goes through `FileSystemEngine::`

Everything the preload (and the lazy fallback) touches is read with `FileSystemEngine::ReadFile` / `ReadFileBinary`, written with `WriteFile` / `WriteFileBinary`, listed with `GetFilesInPath`. Nothing in the UI uses `fopen`, `std::ifstream`, `pugi::load_file`, `std::filesystem::exists` or `SDL_RWFromFile`. This is not style: the bake read log (`FileSystemEngine::StartReadLog`), `ZipVFS`, the Emscripten bundles (`MountArchive`) and the Android file system all sit behind it. A read that bypasses it works in the editor and disappears from packaged builds.

State of the code (audited 2026-12-17): documents (`UiDocument.cpp:133`), CSS (`UiCssParser.cpp:317`), fonts (`UiFontLibrary.cpp:69,187`, `UiRenderer.cpp:188,738`), SVG (`UiSvg.cpp:30`), textures (`Texture.hpp:70`), sounds and banks (`SoundManager.cpp:364,504`), models (`skinned_model.cpp:754,1309`), localisation (`Localisation.cpp:45`) and videos (`AssetRegistry.cpp:316`) already comply. The only direct file access left in the UI is development-only: `UiSourceSync.cpp` (`std::ifstream`, compares the source folder with the staged copy, `#ifndef DISTRIBUTION`) and `UiLint.cpp` (Studio lint). Both stay and are the only allowed exceptions.

What this means for the design:

- **A leaf counts as read only if its real loader reads it.** The log records successful `ReadFile`/`ReadFileBinary`/`Write*` below `GameData/`. `GetFilesInPath`, `GetFileModificationTime` and probes of missing files are **not** recorded, and `FileSystemEngine` has no `Exists`. So the static closure of 3.1 is not enough on its own: for every leaf the dry run cannot reach (a `:hover` image, a `sound-enter`, a `@font-face`, a `<Model>` in a page that is never built), `UiPreload` calls the same loader entry the runtime calls (`UiImageAtlas::Get`, `SoundManager::LoadOrGetSoundFileBuffer`, `UiFontLibrary::RegisterFace`, `AssetRegistry::Get*FromFile`). It never "checks the file exists" some other way.
- **A missing leaf is found by the loader failing.** The failure is logged at preload time with the owner, document and line (`UiMarkupLog`), instead of at the first click.
- **One path spelling.** Paths are normalised before use (`UiActions::NormalizeLayoutPath`: `ui/x.xml` → `GameData/ui/x.xml`) so the dedupe set, the document cache and the read log agree. Packaging matches case-insensitively, the preload keeps the spelling the markup uses.
- **No side files.** Preloading writes nothing and keeps no manifest.
- **Worker threads are fine.** `FileSystemEngine` and its read log are thread-safe, so the CPU part of an async preload (3.5) may read on a worker.
- **Enforced, not remembered.** Task 9.1 adds an audit step (below) and task 9.5 checks the bake list.

### 3.7 The tripwire (what keeps the rule true)

Every UI loader that does real work on a cache miss (document parse, image decode, font face, glyph, sound buffer, model) calls `UiPreload::NoteLoad(kind, path)`. When that happens **outside** the load window and outside a `Page` call it is a lazy load:
- one log line per path: `[UI-LAZY] image GameData/x.png (owner: Player)`, and the line says the fix (3.8);
- counters per kind, readable by tests (`expect_lazy_loads <op> <n> [kind]`, reset with `reset_lazy_loads`);
- with `-ui_strict_preload` (tests, CI) it is an error (`UiMarkupLog::Error`, so `expect_ui_errors 0` fails the script); `expect_lazy_loads == 0` fails a script either way.

### 3.8 What the developer writes

| Case | Developer writes |
|---|---|
| kit and engine pages, HUD built in a constructor or at level load, billboards, world panels, pages pushed from markup, `UiMenus::PauseMenu = ...` | **nothing** |
| native elements built from stock elements (the crosshair, awareness arrows, joystick, progress bars), built at level load | **nothing** (3.9) |
| a page that C++ pushes later and no markup, constructor or setting ever names (for example `Push("ui/inventory.xml")` from `Update`) | **one line** in that entity's `LoadAssets`: `UiPreload::Page("ui/inventory.xml");` beside the `PreloadAssets()` calls it already has |
| a native element created later (a hit marker, a popup) | **one line** in that entity's `LoadAssets`: `UiPreload::Native<UiHitMarker>();` (3.9) |
| a texture or sound named by data, not by a constructor (debuff icons) | the data's owner loads it in its `LoadAssets` with `AssetRegistry::GetTextureFromFile(path)`, as for any texture |

The tripwire prints the exact line with the entity or element class when one is missing.

**Decision (owner, 2026-12-17): the one-liner is the mechanism. No recorder, no `preload.json`.** The lines the games need today are listed in 9.7.

### 3.9 Native (C++) elements

A native `UiElement` tree (the crosshair, awareness arrows, mobile controls, debuff icons, the loading canvas) has no document, so the closure walk of 3.1 cannot see it. Its assets are strings that C++ sets: `UiCrosshair`'s constructor sets six `ImagePath`s (five of the images are added as children) and `PixelShader = "fs_ui_textured_point"` (`Crosshair.cpp:16-66`). The stock elements fetch them while drawing (`UiImage.hpp:17-33`, `UiButton.hpp:92-101`, `UiProgressBar.hpp:72-76`, `UiTextBox.hpp:251-259`); `UiVideo` fetches its video in its own method (`UiVideo.hpp:32`); `UiText` loads its font in the constructor (`UiText.hpp:30`) and rasterises glyphs on measure.

Today this works by accident for one case. `AssetRegistry::EndLevelLoad` runs two main-loop frames after the level load (`EngineMain.cpp:754-757`), so an element drawn on the first frames loads synchronously inside the window, which is why the crosshair looks right. An element first drawn later (a hit marker, a debuff icon, a message) loads asynchronously and pops in, and a texture first requested outside the window is not marked used, so the next level load frees it. `UiDebuffIcon` also takes `getHandle()` straight after the request (`UiNpcDebuffs.h:20`), which can be invalid while the texture is still streaming.

Same rule as markup: preloading is running the element's own path, inside the window, with nothing to list.

- **`virtual void UiElement::PreloadAssets()`**, default empty, loads **this element's** assets through the normal loaders (inside the window the registry is synchronous). Engine overrides: `UiImage`, `UiButton`, `UiTextBox` (`ImagePath`), `UiProgressBar` (both images), `UiText` (its font, the glyphs of its localised `text`, digits and Basic Latin), `UiVideo` (`VideoPath`), `UiCustomShaderImage` and any element with a `PixelShader` set (the named program). `UiPreload::Tree(root)` visits a subtree. **A game's element made of stock elements needs no code.**
- **Who calls it, nothing to write:**
  - the warm frame of 3.3 walks the live native tree (`EngineMain::Viewport`) and the content of every live `UiWorldSurface` / `UiBilboard` (`ContentRoot()`), inside the load window;
  - while an owner scope is open (the throw-away pass of `PreloadEntityType`, the entity's `LoadAssets`) every native or markup element created registers with the scope and is warmed when the scope closes, before the throw-away is destroyed (the UI constructors push `this` onto the scope's list, free when no scope is open). `VideoInWorldTest::LoadAssets` builds a `UiVideo` and a billboard, and is covered without a line;
  - `LoadingScreenSystem::SetLoadingCanvas` and `SetLoadingScreen` warm the canvas at once, because it is shown before anything else.
- **Created later:** `UiPreload::Native<UiHitMarker>();` in the owning entity's `LoadAssets`. It builds a throw-away instance, calls `PreloadAssets()` over its tree and destroys it, the pattern `InventoryMenu::LoadAssets` already uses for meshes (`new StaticMesh`, `PreloadAssets()`, `delete`). The element needs a default constructor that sets its paths, as `UiCrosshair` does.
- **Named by data:** no new API. The owner of the data calls `AssetRegistry::GetTextureFromFile(path)` in its `LoadAssets`; the element finds the texture in the registry. The path must be spelled exactly the same (the registry key is the string).
- **A custom element that loads its own kind of asset** overrides `PreloadAssets()`, the way an entity overrides `LoadAssets()`. The tripwire hooks the stock fetch sites (a texture still not valid after the window) and names the class: `[UI-LAZY] texture GameData/x.png (element: UiMyThing)`.
- Sounds played from native code follow the existing convention: loaded in the owner's `LoadAssets` through `SoundManager`.
- Native elements use the asset registry, not `UiImageAtlas`, so the stale-handle fix of 3.4 does not apply; loading inside the window marks the asset used, which is what keeps it.

## 4. Tasks (in order; each ends with its Check)

**9.1 Tripwire, counters and the file-access audit, no behaviour change.** `UiPreload::NoteLoad`, hooks in the loaders of 3.7, `ui.lazy_loads*` readable by `expect`, `-ui_strict_preload`, console `ui_lazy_report`. Audit (3.6): search `source/Engine` (UI, `SoundSystem`, `Texture.hpp`, `skinned_model.cpp`, `AssetRegistry.cpp`, `Localization`, `LoadingScreen`) for `fopen`, `ifstream`, `ofstream`, `load_file`, `std::filesystem::exists/directory_iterator/last_write_time/file_size`, `SDL_RWFromFile`; every hit outside `UiSourceSync.cpp` and `UiLint.cpp` is moved onto `FileSystemEngine::`. Keep the search as a script under `Tools/` that exits 1 on a new hit, and run it in the build orchestrator's checks. *Check:* run `p3_pages`, `kit_menus`, `p5_*`; the report lists today's lazy loads by kind and path (paste the baseline into this file); the audit script exits 0.

**9.2 Static closure.** The walker of 3.1 and the argument kinds of `UiActions`. Console `ui_preload_dump <path>`. *Check:* the dump of `pause.xml` lists settings, the three tabs, rebind, save/load, confirm, every component, CSS, image, font face and sound they use. Lint fails an action without a kind.

**9.3 Inert dry run.** Inert build, scratch pass, fonts and glyphs, images, SVG, sounds, models. Console `ui_preload <path>`. *Check:* after `ui_preload` of the pause page, walking the whole settings chain gives `ui.lazy_loads == 0`; no sound played, no root registered, `PlayerHudView::Latest()` unchanged. A test compares the inert tree with the real tree of the same document (same elements and ids).

**9.4 Entity and API integration.** Owner scope in `PreloadEntityType`, `LoadAssetsIfNeeded`, the async job; `NoteRequest` in every API of 3.2 (including `KitSettingsMenu::RegisterTab`); preloading page-path settings; `UiKit::Preload()` as constant assets (kit pages, the legacy font `Kingthings_Calligraphica_2.ttf`, `white.png`, `border.png`, the plane model). Native side (3.9): `UiElement::PreloadAssets()` and the stock overrides, `UiPreload::Tree`, `UiPreload::Native<T>()`, scope registration in the UI constructors, canvas warm in `SetLoadingCanvas`/`SetLoadingScreen`. *Check:* load a level headless, then open pause and every tab: `ui.lazy_loads == 0`. `Player::LoadAssets` Tracy zone shows the HUD cost. A test element made of `UiImage`, `UiText` and `UiProgressBar` added to the viewport at level load shows no lazy load on its first draw; the same element created at runtime shows one until `UiPreload::Native<T>()` is added.

**9.5 Warm frame and packaging.** `UiSystem::WarmFrame()` before the loading screen closes (markup roots and the native tree of 3.9). Make `finalize_gamedata.py` print "UI documents under `GameData/ui` (not `tests/`) read by no map list". *Check:* bake one map; its `.files.txt` now lists the pause page chain, kit sounds and fonts; packaged build and the Emscripten bundle contain them. The first HUD frame decodes nothing (`ui.lazy_loads == 0` from the first frame).

**9.6 Async, language, handle fix, hot reload.** The queue of 3.5, the string-table glyph warm on language change, the `UiImageAtlas` handle fix of 3.4, hot-reload re-run. *Check:* spawn an NPC type through `PreloadEntityTypeAsync` with a billboard, no assert, no hitch; change language, no lazy glyph; load two levels in a row, no dangling texture (run with the bgfx debug layer where available).

**9.7 Per-game lines.** Run after 9.4, with the tripwire in strict mode, once per game. Audit of 2026-12-17 (searched for layout loads, page settings, native elements and asset paths in each game's sources):

| Game | Automatic, no line | Line to add |
|---|---|---|
| StealthAction | HUD markup (`PlayerHudView` `LoadLayout`, built by the Player constructor); pause (`GameStart.cpp:425`); NPC billboard (`NpcHumanBase.cpp:28`); native `UiCrosshair`, `UiNpcAwareness` (arrow), `UiJoystick` and mobile controls, `ScoreIndicator`, `UiDefaultLoadingScreen`; `VideoInWorldTest` (builds its UI inside its own `LoadAssets`) | **Debuff icons.** `ui/debuffs/disb.png`, `stun.png`, `qs.png` are hard-coded in the `Debuff` subclass constructors and first requested when a debuff is applied (`UiDebuffIcon`, `UiNpcDebuffs.h:20`). Add `DebuffFactory::PreloadAssets()` (builds each registered debuff, loads its `iconPath`) and call it from `NpcHumanBase::LoadAssets` (`NpcHumanBase.cpp:952`). `UiLocationTileDrop` has no caller (`Player.cpp:779` is commented out): nothing |
| ShooterGame | HUD (`UI/Player/PlayerHudView.cpp:73`), pause (`GameStart.cpp:395`), NPC billboard, crosshair, joystick, `HudStatElement`, `UiDefaultLoadingScreen` | the same debuff line in `NpcHumanBase::LoadAssets` (`NpcHumanBase.cpp:960`; it has the same `Debuff` classes, check the icon paths) |
| SlasherGame | `ui/game_settings.xml` through `KitSettingsMenu::RegisterTab` (automatic once 9.4 preloads in `RegisterTab`), `UiDefaultLoadingScreen` (`GameStart.cpp:61`), `CombatHud` (stock `UiProgressBar`, `white.png`) | none expected |
| SimGame | kit pages only; no game UI code found | none |
| HorrorGame | out of scope (D9): never edited | none |

The search covers C++ that names a layout, a page setting or an asset path; UI that a script opens is not covered (scripts were not searched). *Check:* every game's `ui_lazy_report` after a level load plus pause and settings is empty.

**Tests to add:** `Tools/ui/scripts/StealthAction/p9_preload.uitest` (level load, pause, settings, tabs, rebind, tooltip, scene view; `expect_lazy_loads == 0`), plus an `expect_lazy_loads == 0` line at the end of `kit_menus`, `p3_pages`, `p5_worldpanel`, `p8_scene`. UIDB: store the computed closure per document (`dependencies`) so Studio can show what a page pulls and lint reports a missing file at level load instead of at first click.

## 5. Risks and how each is handled

| Risk | Handling |
|---|---|
| level load gets slower | dedupe by path; only entity types present in the level; measure with the `UiPreload` Tracy zone; budget in 9.4's Check |
| memory (font and image atlas pages) | pages are capped already (`kMaxPages`); preload fills them earlier, not bigger; models only for owners present |
| inert build differs from the real build | one shared `UiBuilder`; the 9.3 tree comparison test |
| game classes with side effects run during preload | inert builds never construct code-behind; real instances are only warmed (3.3) |
| UI built off the main thread | queue (3.5) |
| test fixtures preloaded and shipped | roots come only from calls and settings, never from a folder scan, so `ui/kit/tests` is untouched |
| a request the engine cannot see | tripwire log and test, then the one-liner (3.8, 3.9); the per-game lines of 9.7 |
| a native element created at runtime pops in or hands out an invalid texture handle | `UiPreload::Native<T>()` (3.9); the tripwire names the element class |
| a read that bypasses `FileSystemEngine` (works in the editor, missing in packaged and web builds) | the audit script of 9.1 in the build checks; preload reads leaves only through their real loaders; 9.5 compares the bake list with the files the page chain needs |

## 6. Out of scope

Streaming UI assets in the background after the level starts (the goal is the opposite). Other render backends and the other three games are verified after StealthAction, as in earlier phases.

## 7. Implementation notes (2026-12-17)

Code: `source/Engine/UI/Preload/UiPreload.{h,cpp}` (everything below lives there unless another file is named). Built and tested on StealthAction, dx11, headless. ShooterGame, SlasherGame and SimGame carry the same engine code and the lines of 9.7 but were **not built**.

**What happens at a level load.** `UiSystem::ResetViewport` starts a new epoch (`BeginEpoch`: forgets what was preloaded, drops the atlas entries that point at registry textures). Each entity's `LoadAssets` runs under `UiPreload::Owner(ClassName)` (`Entity::LoadAssetsIfNeeded`, `PreloadEntityType`, the async job), so a page opened from it is preloaded and a lazy load names it. `Level::LoadLevel` ends with `UiSystem::WarmFrame()` just before the loading screen closes: the queue other threads filled, `KitPreloadPages()`, the two white fallback textures, style + layout + paint of every live root, `UiPreload::Tree(Viewport)` (`PreloadAssets()` of every native element already on the viewport: the crosshair, the awareness arrows, `CombatHud`), the glyphs, the atlas and glyph uploads. `UiPreload::Arm()` runs when `EndLevelLoad` runs: from there a load outside a preload is lazy.

**`UiPreload::Page(path)`.** Static closure of the document (imports, components, snippets, style sheets with `url()` in every state, `@font-face`, `@import`, images, sounds, models, `Push`/`PushMenu`/`Replace`/`ContextMenu` targets and `PlaySound`, `tooltip-layout`), leaves loaded through their real loaders, then one **inert build** of every page in the closure (`LoadNested` with no code-behind class, `UiSystem::PreloadPass` = style, layout, paint into a scratch tree), so glyphs, rasterised drawings and scene-view models are loaded too. Called from another thread it queues for the main thread (`ProcessQueue`, run in `WarmFrame` and each `UiSystem::Update`). The engine calls it for: `UiElem::Load` / `LoadNested` inside a level load or an owner's `LoadAssets` (`NoteRequest`; covers `UiHost`, tooltips, world surfaces, billboards, loading screens, pushed pages), `KitSettingsMenu::RegisterTab`, `UiMenus::PauseMenu` and `ConfirmChangesPage` (type `UiPreload::PagePath`: assigning a path preloads it), the kit's code-built pages (`KitPreloadPages`).

**Additions the plan did not name.**
- `UiPreload::Images(group, paths)`: images that data picks at runtime and no page names. The kit uses it for the input icons (`InputIconLibrary::AllIconPaths()`: every key, mouse button and the four controller families; 146 files), because the icon shown depends on the binding and the pad.
- Inline icons of a label (`UiElemLabel`, input prompts) now come from the image atlas like every image, not from the registry as a separate texture.
- `UiPreload::NoteTree(element)`: a native tree handed to `UiWorldSurface::SetContent` is preloaded when that happens in a load or an owner's `LoadAssets`. A billboard adds its elements to `ContentRoot()` directly, so `WarmFrame` also walks every live surface (`UiWorldSurface::PreloadContent()`).
- Native elements: `UiElement::PreloadAssets()` (virtual) on `UiImage`, `UiButton`, `UiTextBox`, `UiProgressBar`, `UiVideo`, `UiText`; `UiPreload::Native<T>()` builds a throwaway instance and calls it. **No game needs a `Native<T>()` line today**: every native element the games build is built in a constructor or `Start` during the load, and `WarmFrame` walks the viewport. The line is for an element built later.
- The tripwire asks the asset registry (`AssetRegistry::IsTextureResident`, `IsVideoResident`, `SoundManager::IsFileBufferLoaded`) before it counts a first draw, so a texture the game loaded itself is not a lazy load. Paths read during a load stay known for the epoch (`g_known`); lazy ones are reported once (`g_reported`, cleared by `reset_lazy_loads`).
- Debuff icons: `DebuffFactory::PreloadAssets()`, called from `NpcHumanBase::LoadAssets` in StealthAction and ShooterGame.
- Test and console commands: `expect_lazy_loads <op> <n> [kind]`, `reset_lazy_loads`, `expect_inert_match <page>`; console `ui_preload`, `ui_preload_dump`, `ui_lazy_report`, `ui_native_probe <image> [raw]`, `ui_native_probe_clear`. `-ui_strict_preload` turns a lazy load into a UI error; `-ui_no_preload` turns the whole preload off (no `Page`, no warm frame), to measure it or to tell whether a failing test depends on it. A preload does not report `variable '...' is not set` (a page is painted before the game has set its variables); the real frame still does.
- Language change and hot reload: `ProcessQueue` warms the glyphs of the new language's strings; `PollHotReload` runs inside a non-inert scope and calls `InvalidateAll()` (closures and inert builds are computed again).

**Checks and tools.**
- `Tools/ui/check_ui_file_io.py` fails on `fopen`, `std::ifstream/ofstream`, `std::filesystem::exists/directory_iterator/last_write_time/...` and `SDL_RWFromFile` in `source/Engine/UI`, `source/Engine/Localization` and each game's `UI/` folder. Allowed: `UiSourceSync.cpp` (development only), `UiLint.cpp` (writes the report), the two `WeaponIconBaker.cpp` (development tools that write the baked icon).
- Lint: error `preload-action-path` when a built-in action whose first argument is a path declares no `UiActionPath`.
- `finalize_gamedata.py` (`gamedata_package.report_unread_ui`): prints the UI pages and style sheets under `ui/` (not `tests/`) that no map list mentions. **The bake lists made before this phase list none of the kit pages** (`ui/kit/pages/*.xml` are reported); with `--used-only` those pages would be deleted from a package. Bake again after this phase, and read the report.

**Tests** (`Tools/ui/scripts`): `Common/p9_preload` (pause, settings, every tab, save/load, rebind: no lazy load of any kind), `Common/p9_lazy_detect` (a page nothing preloaded is counted; after `ui_preload` it is not), `Common/p9_native` (a native image preloaded like handed-over content is silent, a raw one is reported), `Common/p9_inert` (inert and real build have the same elements and ids), `StealthAction/p9_levels` (a second level load starts a new epoch, nothing dangles, zero lazy loads). `expect_lazy_loads == 0` was added to `kit_menus`, `p3_pages`, `p5_worldpanel`, `p8_scene`; the three fixtures-based ones call `ui_preload` on their page first.

**Full suite, dx11, StealthAction, 2026-12-17** (`Common` + `StealthAction` scripts, 53, run from a folder whose `GameData` is a junction to the source GameData): 44 pass, 9 fail. All 9 fail identically with `-ui_no_preload`, so the preload does not cause them: `kit_nav` and `stealth_pause` (`expect ... focus == 1: got 0` after `ui_focus`), `p1_errors`, `p2_events`, `p2_stack`, `p8_text_events` (`expect_ui_warnings`: five extra warnings, the `player_hud.xml` "variable ... is not set" ones the HUD logs at its first frame), `p1_gamethread`, `p6_dropdown` (`expect_roots`: the game has five roots since phase 5: the three layers, the HUD, the pointer), `smoke` (`action does_not_exist` is meant to fail). They were not investigated or fixed here.

**Not done.**
- UIDB `dependencies` (the computed closure per document for Studio) and a lint check that a page's closure files exist.
- A glyph rasterised by the legacy `UiRenderer::MeasureText` path is not reported by the tripwire (the legacy text path is not in `NoteLoad`).
- Scene views (the UI holders of registry models) live in pages and HUDs that `ResetViewport` clears with the level, so a level change leaves no model handle in UI; the loading screen persists across levels, so a scene view inside a loading screen would keep its model handle (not handled, not tested). `StealthAction/p9_levels` loads a second level and runs without a crash; the bgfx debug layer was not run.
- The other three games were not built; the engine changes they depend on (`UiMenus::PauseMenu` is a `UiPreload::PagePath`) assign and read as before.
