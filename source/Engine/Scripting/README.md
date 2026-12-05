# Engine scripting API (shared by handwritten scripts and visual scripting)

There is one engine API for all scripting. `RsApi.h` describes it once, next to the C++ declarations; `ScriptHost` binds that description to rscript, so a handwritten `.rscript` file calls exactly the natives a node graph does. The node editor adds no API of its own: it loads the file dumped from the same registry (`--dump-script-api`) and its generated code is ordinary rscript running on the same `ScriptHost`.

`RsApi.h` is the registration half of `rscript/docs/VISUAL_SCRIPTING_DESIGN.md` section 3: header only, no dependency on rscript or the rest of
the engine. Annotate classes, events and free functions next to their declaration (`RS_CLASS`, `RS_EVENT0`, `RS_EVENT`, `RS_METHOD`,
`RS_PURE_METHOD`, `RS_FUNCTION`, `RS_PURE_FUNCTION`) and `rs::Registry::Get().DumpApiJson()` writes the file the node editor loads
(Load API...). `rgraph::Library::LoadFunctionsJson` reads it; a contract test in `rscript/tests/test_rgraph.cpp` uses its output.
`RsEngineTypes.h` names the engine value types (`vec3`, `vec2`, `quat`).

Check the registry without the engine (GCC and MSVC `/std:c++20 /W4` both pass):

    g++ -std=c++20 RsApiTest.cpp -o rsapi_test && ./rsapi_test api.json

## Done
- The registry, the macros, the API JSON dump with the events table, the C++ side of events (`rs::Event`).
- `RS_CLASS(Entity, Entity)` with `Destroy`, `DestroyWithDelay` and `Teleport` registered in `Entity.h`.
- `--dump-script-api[=file]` in `EngineMain::Init`: writes the JSON (default `script_api.json`) and exits.
- Built with the engine's own CMake build and run: `StealthAction.exe --dump-script-api=api.json` writes the three Entity methods (checked 2026-12-05). The game itself was not played.

## Not done yet (needs the engine build and the rscript runtime inside the engine)
- linking the engine library whole-archive so engine classes in unreferenced object files register;
- stable entity ids, the script handle, the native thunks that call the registered methods, a virtual `GetScriptClass` for downcasts;
- the event dispatch that `Subscribe` / `Wait` use, and persistence of subscriptions (design 6);
- the `logic_graph` entity (loads the generated `.g.rscript`, exposes `var_<symbol>` keyvalues) and the Play hook in the map editor;
- fault -> node mapping for the debug inspector.
