#include "EngineMain.h"

#include <LevelObjectFactory.h>
#include <fstream>
#include <filesystem>
#include "Scripting/RsApi.h"
#if defined(ENGINE_RSCRIPT_AOT)
#include "Scripting/ScriptBake.h"
#endif
#include "Scripting/ScriptHost.h"
#include <Time.hpp>
#include "Screenshot.h"
#include <Physics.h>
#include "SkeletalMesh.hpp"
#include <SoundSystem/SoundManager.hpp>
#include <Particle/ParticleEmitter.h>
#include <DebugDraw.hpp>
#include <UI/UiRenderer.h>
#include <UI/Test/UiTestRunner.h>
#include <UI/Studio/UiLint.h>
#include <Console/ConsoleStdin.h>
#include <UI/UiDragDrop.h>
#include <UI/Render/UiLayers.h>
#include <UI/Render/UiGpu.h>
#include <UI/Preload/UiPreload.h>
#include <UI/UiSystem.h>
#include <UI/Preview/UiDatabase.h>
#include <UI/Render/UiPainterTestCard.h>
#include <LoadingScreen/LoadingScreenSystem.h>
#include <UI/WorldSpace/UiWorldSurface.h>
#include <UI/SceneView/UiElemSceneView.h>
#include <FileSystem/FileSystem.h>
#include <BehaviourTree/BehaviorTree.h>
#include <AiPerception/AiPerceptionSystem.h>
#include <Console/Console.h>
#include <Console/ConsoleDefaultCommands.h>
#include <LevelTraversalSystem.h>
#include <AssetRegistry.h>

#include <BgfxStateManager.h>
#include <Renderer/Abstractions/ViewIdManager.h>
#include <Renderer/RenderCameraManager.h>
#include <BgfxResetManager.h>

#include <FileSystem/NativeFileSystem.h>
#include <FileSystem/ZipVFS.h>

#include <memory>

#include <UI/UiNavigation.h>
#include <UI/UiFocusPointer.h>

#include <Profiling/ResourceStatistics.hpp>

#include <Analytics/AnalyticsSystem.h>

#include <Logger.hpp>

#include <tracy/tracy/Tracy.hpp>

#include <Network/NetworkManager.h>

#include <Localization/Localisation.h>

#include <Ecs/Ecs.h>
#include <Ecs/Integration/LevelThreadPoolAdapter.h>
#include <Particle/SoftShadowSystem.h>

#include <UI/Reflection/UiElementRegistry.h>
#include <UI/Editor/UiEditor.h>

EngineMain* EngineMain::MainInstance = nullptr;

UiViewport EngineMain::Viewport;

#if __EMSCRIPTEN__

#include "emscripten/emscripten.h"
#include "emscripten/html5.h"
#include "FileSystem/FileSystem.h"

EM_JS(int, canvas_get_width, (), {
return canvas.width;
    });
EM_JS(int, canvas_get_height, (), {
  return canvas.height;
    });

#endif // __EMSCRIPTEN__

EngineMain::~EngineMain()
{
    GameUpdateSingleThreadPool->Stop();
    AssetRegistry::StopLoaderThread();

    NetworkManager::Shutdown();
    FileSystemEngine::Shutdown();
    Level::Current->CloseLevel();
	UiSystem::Shutdown();
	UiRenderer::Shutdown();
    ParticleEmitter::DestroyBillboardVao();

    // The last level (its BSP data, entities' resources) and every cached asset are still alive after CloseLevel;
    // free them here, while bgfx is still up, the same way OpenLevel retires the previous level.
    Level::DestroyCurrent();
    AssetRegistry::ClearMemory(false);

    ShaderManager::Shutdown();

    delete GameUpdateSingleThreadPool;
    GameUpdateSingleThreadPool = nullptr;
}

void EngineMain::UpdateScreenSize()
{
    glm::ivec2 oldScreenSize = ScreenSize;

#if __EMSCRIPTEN__
    int width, height;
    EMSCRIPTEN_RESULT result = emscripten_get_canvas_element_size("#canvas", &width, &height);
    if (result == EMSCRIPTEN_RESULT_SUCCESS)
    {
        ScreenSize = ivec2(width, height);
    }
    else
    {
        Logger::Warning("failed to get screen resolution");
    }
#else
    int w, h;
    SDL_GetWindowSize(Window, &w, &h);
    ScreenSize.x = w;
    ScreenSize.y = h;
#endif

    if (ScreenSize != oldScreenSize)
    {
        BgfxResetManager::SetResolution(ScreenSize);
    }
}

void EngineMain::ToggleFullscreen()
{
    if (Arguments.find("lock_window") != Arguments.end())
        return;   // a tool owns the window (UI Studio embeds it)


    Uint32 FullscreenFlag = SDL_WINDOW_FULLSCREEN_DESKTOP;
    bool IsFullscreen = SDL_GetWindowFlags(Window) & FullscreenFlag;



    // Toggle fullscreen
    SDL_SetWindowFullscreen(Window, IsFullscreen ? 0 : FullscreenFlag);



    SDL_ShowCursor(SDL_ENABLE);

}

void EngineMain::initGame()
{
    Entity* ent = LevelObjectFactory::instance().create("gamestart");

    if (ent == nullptr)
    {
        Logger::Log("failed to create gamestart entity");
        return;
    }
    Level::Current = new Level();
    Level::Current->AddEntity(ent);
    ent->Start();

    //ShaderManager::CompilePSOsFromFile("GameData/PSOs/pso_cache.json");

    return;

    Level::OpenLevel("GameData/Maps/test2.map");


    for (size_t i = 0; i < 000; i++) 
    {
        float angle = i * 0.1f; // Angle step controls tightness of the spiral
        float radius = 1 + 0.05f * i; // Radius increases over time
        float x = radius * cos(angle) + 10;
        float y = 50;
        float z = radius * sin(angle);

        Entity* ent = LevelObjectFactory::instance().create("testnpc");

        ent->Position = vec3(x, y, z);
        ent->Start();

        Level::Current->AddEntity(ent);
    }

}

void EngineMain::InitInputs()
{

    Input::AddAction("click")->AddMouseButton(0);


}

// ---- bake launch flags (Docs/BAKE.md) -------------------------------------------------------------------------------------------------------
namespace
{
    // --bake_map_files=<dir> --map <file>: record every GameData file read from process start; after 1 s of level game time write
    // <dir>/<map>.files.txt and quit.
    bool g_bakeMapFiles = false;
    std::string g_bakeMapDir;
    std::string g_bakeMapFile;   // the --map value
    constexpr double kBakeMapGameTimeSeconds = 1.0;

    [[noreturn]] void BakeFail(const char* message)
    {
        std::fprintf(stderr, "%s\n", message);
        std::fflush(stderr);
        std::exit(2);
    }

    bool HasValue(const std::map<std::string, std::vector<std::string>>& args, const char* key)
    {
        auto it = args.find(key);
        return it != args.end() && !it->second.empty() && !it->second[0].empty();
    }

    // Checks the combinations of the bake flags; the process exits with 2 on a mistake.
    void ValidateBakeFlags(const std::map<std::string, std::vector<std::string>>& args)
    {
        const bool scripts = args.count("bake_scripts") != 0;
        const bool mapFiles = args.count("bake_map_files") != 0;
        if (scripts && mapFiles)
            BakeFail("error: --bake_scripts and --bake_map_files cannot be used together (each bake is its own run)");
        if (scripts && !HasValue(args, "bake_scripts"))
            BakeFail("error: --bake_scripts needs an output folder: --bake_scripts=<dir>");
        if (mapFiles && !HasValue(args, "bake_map_files"))
            BakeFail("error: --bake_map_files needs an output folder: --bake_map_files=<dir>");
        if (mapFiles && !HasValue(args, "map"))
            BakeFail("error: --bake_map_files needs the map to open: --map <file> (for example --map aitest.bsp)");
        if (args.count("script_aot_report") && (scripts || mapFiles))
            BakeFail("error: --script_aot_report cannot be combined with a bake flag");
    }

    [[noreturn]] void NoAotBuild(const char* flag)
    {
        std::fprintf(stderr, "error: %s needs a build with rscript Native AOT (configure with -DENGINE_RSCRIPT_AOT=ON)\n", flag);
        std::fflush(stderr);
        std::exit(2);
    }

    // Called once per frame after the frame finished: writes the manifest and exits when the level ran for one second.
    void TickBakeMapFiles(bool loading)
    {
        if (!g_bakeMapFiles || loading || Level::Current == nullptr) return;
        std::string levelFile = Level::Current->filePath;
        std::replace(levelFile.begin(), levelFile.end(), '\\', '/');
        const std::string levelName = std::filesystem::path(levelFile).filename().string();
        const std::string wanted = std::filesystem::path(g_bakeMapFile).filename().string();
        auto lower = [](std::string s) { std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); }); return s; };
        if (levelName.empty() || lower(levelName) != lower(wanted)) return;   // the --map level is not the current one yet
        if (Time::GameTime < kBakeMapGameTimeSeconds) return;

        const std::vector<std::string> files = FileSystemEngine::ReadLogSorted();
        std::error_code ec;
        const std::filesystem::path dir = std::filesystem::absolute(std::filesystem::path(g_bakeMapDir), ec);
        std::filesystem::create_directories(dir, ec);
        const std::filesystem::path out = dir / (std::filesystem::path(g_bakeMapFile).stem().string() + ".files.txt");
        {
            std::ofstream f(out, std::ios::binary | std::ios::trunc);
            if (!f)
            {
                std::fprintf(stderr, "error: cannot write %s\n", out.string().c_str());
                std::fflush(stderr);
                std::exit(1);
            }
            for (const std::string& p : files) f << p << '\n';
        }
        std::printf("bake_map_files: %zu files -> %s\n", files.size(), out.string().c_str());
        std::fflush(stdout);
        std::exit(0);
    }
}

void EngineMain::Init(std::vector<std::string> args)
{

#ifdef DISTRIBUTION
    DebugUiEnabled = false;
#endif // DISTRIBUTION

    BgfxResetManager::Reset();

    tracy::SetThreadName("Main Thread");

    Arguments = ParseCommands(args);

    ValidateBakeFlags(Arguments);
    if (Arguments.count("bake_map_files"))
    {
        g_bakeMapFiles = true;
        g_bakeMapDir = Arguments["bake_map_files"][0];
        g_bakeMapFile = Arguments["map"][0];
        // No file system backend exists before the lines below, so nothing can have been read yet: this records from process start.
        FileSystemEngine::StartReadLog();
    }

    // --dump-script-api[=file]: write the API the node editor loads (Load API...) and exit; no window, no level.
    if (Arguments.count("dump-script-api"))
    {
        const auto& v = Arguments["dump-script-api"];
        const std::string path = v.empty() ? std::string("script_api.json") : v[0];
        std::ofstream(path, std::ios::binary) << rs::Registry::Get().DumpApiJson();
        std::exit(0);
    }

    if (FileSystem == nullptr)
        FileSystem = std::make_shared<NativeFileSystem>();

	FileSystemEngine::AddFileSystem(FileSystem);
    FileSystemEngine::AddFileSystem(std::make_shared<ZipVFS>(FileSystem.get()));

    LevelObjectFactory::instance().registerDefaults();

    // --script-selftest: a script calls registered methods on a real Entity; exits 0 when it works.
    if (Arguments.count("script-selftest"))
    {
        const std::string r = rs::ScriptHost::SelfTest();
        std::printf("script selftest: %s\n", r.empty() ? "ok" : r.c_str());
        std::exit(r.empty() ? 0 : 1);
    }

    // --bake_scripts=<dir>: compile every script of GameData/scripts and write the Native AOT C++ sources (target 'bake').
    if (Arguments.count("bake_scripts"))
    {
#if defined(ENGINE_RSCRIPT_AOT)
        std::fflush(stdout);
        std::exit(ScriptBake::BakeScripts(Arguments["bake_scripts"][0]));
#else
        NoAotBuild("--bake_scripts");
#endif
    }

    // --script_aot_report: how many scripts the running build serves from its Native AOT table.
    if (Arguments.count("script_aot_report"))
    {
#if defined(ENGINE_RSCRIPT_AOT)
        std::fflush(stdout);
        std::exit(ScriptBake::Report());
#else
        NoAotBuild("--script_aot_report");
#endif
    }


#if !defined(DISTRIBUTION)
    {   // The node editor reads GameData/script_api.json (the registered script API): written here when it is missing or outdated.
        // A distribution build never does this: it ships no editor tooling and its game folder is read-only.
        const std::string api = rs::Registry::Get().DumpApiJson();
        if (FileSystemEngine::ReadFile("GameData/script_api.json") != api)
            FileSystemEngine::WriteFile("GameData/script_api.json", api);
    }
#endif
    BehaviorTree::RegisterTypes();

    UiElementRegistry::RegisterBuiltinTypes();

	Localisation::Initialize("GameData/localisation", "en");

    UiDatabase::InitBootstrap();
    UiSystem::Init();

    UpdateScreenSize();

    // ParallelSafe systems split their loops over the level's async-update pool (Ecs.h). Without a pool every
    // ctx.ParallelFor ran on the game thread.
    static LevelThreadPoolAdapter ecsThreadPool;
    EcsScheduler::SetThreadPool(&ecsThreadPool);
    SoftShadows::RegisterSystem();
    EcsScheduler::Finalize();

    Logger::Info("init");

    MainThreadPool = new ThreadPool("Thread Pool");

    MainThreadPool->Start(ThreadPool::GetNumThreadsForThreadPool());

	GameUpdateSingleThreadPool = new ThreadPool("Game Thread Pool");
	GameUpdateSingleThreadPool->Start(1);

	AssetRegistry::StartLoaderThread();

    SoundManager::Initialize();

    Time::Init();

    ConsoleDefaultCommands::RegisterAll();

    UiTestRunner::InitFromArguments();
    UiLint::HandleLaunchArguments();
    ConsoleStdin::InitFromArguments();

    Logger::Info("initPhys");
    Physics::Init();
    Logger::Info("initPhys");

    FileSystemEngine::Init();

    // The animation preview is made of dark greys. The usual format has few steps there, and fewer in blue than in the
    // other colours, which gives them a tint; this one has 10 bits for each.
    if (Arguments.count("anim_preview"))
        Renderer::PreferLowPrecision = true;

    MainRenderer = new Renderer();

    UiRenderer::Init();

    ParticleEmitter::InitBilboardVaoIfNeeded();

    InitInputs();

    BgfxResetManager::SetMaxAnisotropy(true);

    Level::Current = new Level();

    bgfx::touch(0);
	bgfx::frame();


    ImStartFrame();
	RenderImGui();
    bgfx::touch(0);
    bgfx::frame();

    AnalyticsSystem::Set(new AnalyticsSystem());

}

#include <map>
#include <string>
#include <vector>
#include <cctype>
#include <algorithm>
#include <cmath>

std::map<std::string, std::vector<std::string>> EngineMain::ParseCommands(const std::vector<std::string>& args)
{
    std::map<std::string, std::vector<std::string>> out;
    bool positionalOnly = false;
    std::string pendingKey;   // the option token just parsed that can still take the next bare token as its value

    auto isNegativeNumber = [](const std::string& s) {
        if (s.size() < 2 || s[0] != '-') return false;
        if (std::isdigit((unsigned char)s[1])) return true;
        if (s[1] == '.' && s.size() > 2 && std::isdigit((unsigned char)s[2])) return true;
        return false;
        };

    auto isOptionToken = [&](const std::string& s) {
        if (s.empty() || s == "-") return false;
        if (s == "--") return true;
        if (s[0] != '-') return false;
        if (isNegativeNumber(s)) return false;
        return true;
        };

    auto stripDashes = [](const std::string& s) {
        size_t i = 0;
        while (i < s.size() && s[i] == '-') ++i;
        return s.substr(i);
        };

    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& tok = args[i];

        if (!positionalOnly && tok == "--") {
            positionalOnly = true;
            pendingKey.clear();
            continue;
        }

        if (!positionalOnly && isOptionToken(tok)) {
            pendingKey.clear();
            std::string body = stripDashes(tok);

            // --key=value or -key=value
            size_t eq = body.find('=');
            if (eq != std::string::npos) {
                std::string k = body.substr(0, eq);
                std::string v = body.substr(eq + 1);
                out[k].push_back(v);
                continue;
            }

            bool singleDash = (tok.size() >= 1 && tok[0] == '-' && !(tok.size() > 1 && tok[1] == '-'));

            // Single-dash multi-character token
            if (singleDash && body.size() > 1) {
                const std::string* nextTok = (i + 1 < args.size()) ? &args[i + 1] : nullptr;
                bool nextIsValue = nextTok && !isOptionToken(*nextTok);

                if (nextIsValue) {
                    // Treat as long option with value
                    out[body].push_back(*nextTok);
                    ++i; // skip next token
                    continue;
                }
                else {
                    // Treat as grouped short flags if all letters
                    bool allLetters = std::all_of(body.begin(), body.end(), [](char c) { return std::isalpha((unsigned char)c); });
                    if (allLetters) {
                        for (char c : body) {
                            std::string k(1, c);
                            out[k]; // presence
                        }
                        continue;
                    }
                    else {
                        // fallback: treat as long option without value
                        out[body];
                        pendingKey = body;
                        continue;
                    }
                }
            }

            // Single-letter flag: -a
            if (body.size() == 1) {
                out[body];
                pendingKey = body;
                continue;
            }

            // Double-dash long option without value
            out[body];
            pendingKey = body;
        }
        else {
            // The value of the option token right before it (--map x.bsp), if that option has none yet; otherwise positional.
            // Only the immediately preceding option counts: the map is sorted by name, so "the last key without a value" would be the
            // alphabetically last one (after -headless that is the letter 's', not 'map').
            if (!pendingKey.empty() && out[pendingKey].empty()) {
                out[pendingKey].push_back(tok);
                pendingKey.clear();
                continue;
            }
            pendingKey.clear();
            // positional argument
            out["_"].push_back(tok);
        }
    }

    return out;
}


void EngineMain::FinishFrame()
{
    ZoneScopedN("Finish Frame");
    AssetRegistry::AdvanceFrame(); // drives AssetLoadState::lastUsedFrame

    {
        ZoneScopedN("Remove Pending Entities");
        Level::Current->RemovePendingEntities();
        Level::Current->MemoryCleanPendingEntities();
    }

    Camera::Update(Time::DeltaTime);
    Level::Current->FinalizeFrame();


    NavigationSystem::DrawNavmesh();
    NavGrid::DrawDebug();
    AiPerceptionSystem::DrawDebug();

    {
        ZoneScopedN("DebugDraw Finalize");
        DebugDraw::Finalize();
    }

    UpdateScreenSize();

    Camera::ScreenHeight = ScreenSize.y;

    float AspectRatio = static_cast<float>(ScreenSize.x) / static_cast<float>(ScreenSize.y);
    Camera::AspectRatio = AspectRatio;

}

void EngineMain::MainLoop()
{
    
    ZoneScopedN("Frame");
    FrameMark;

    BgfxResetManager::ApplyIfNeeded();



    ImSetFloatingWindowsVisible(DebugUiEnabled);
    if (DebugUiEnabled)
    {
        ImStartFrame();
    }
    

    bool loadedlevel = Level::LoadPendingLevel();

    if (loadedlevel)
    {
        auto pointer = std::make_shared<UiFocusPointer>();
        pointer->ImagePath = "GameData/cat.png";
        pointer->PointerSize = vec2(24.f, 24.f);
        pointer->PointerOffset = 10.f;
        pointer->Document = "GameData/ui/kit/focus_pointer.xml";
        Viewport.AddChild(pointer);
    }

    if (frame == 5) //some platforms require it
    {

        ForceUpdateScreenSize(); //hack to fix some rendering issues that happen on some platforms
        initGame();

        if (pendingRestoreSaveData.LevelData.name.empty() == false)//android restore takes priority of level loading
        {
            GameSaveSystem::LoadGameFromData(pendingRestoreSaveData);
        }

    }

    Viewport.ResetTouchInputs();

    if ((!UiElement::EditModeActive || DebugUiEnabled == false) && !UiWorldSurfaces::AnyFocused())
    {
        for (auto& event : Input::TouchActions)
        {
            auto hit = Viewport.GetHitElementUnderPosition(event.second.position);
            if (hit == nullptr) continue;
            hit->TouchEvents.push_back(event.second);
        }
    }

    Viewport.TouchInputPostProcessing();


    Level::Current->LoadAssets();

	bool simulatedGameTicks = false;

    if (Input::GetAction("dbg_simulate")->Pressed())
    {
		SimulateGameTicksForTime(1000.0f);

        simulatedGameTicks = true;

    }

    if (loadedlevel || simulatedGameTicks)
    {

        LoadingFrames = 0;

        if (loadedlevel)
        {
            if (LevelTraversalSystem::TimeSkip > 0)
            {
                SimulateGameTicksForTime(LevelTraversalSystem::TimeSkip);
            }
        }

        Time::Update();
        Time::DeltaTime = 0.05;
        Time::DeltaTimeF = 0.05f;

        LoadingFrames = 5;

    }
    LevelTraversalSystem::TimeSkip = 0;

    Input::Update();

    UiTestRunner::Tick();
    ConsoleStdin::Poll();

    if (!UiWorldSurfaces::AnyFocused())   // a focused world surface owns the ui_* actions
        UiNavigation::Update(&Viewport);

    UiSystem::Update();

    Viewport.Update();

	if ((UiElement::EditModeActive == false || DebugUiEnabled == false) && !UiWorldSurfaces::AnyFocused())
        UiNavigation::LateUpdate();

    Viewport.UpdateChildrenOffsetRecursive();
    Viewport.FinalizeChildren();
    UiSystem::Finalize();

    Input::UpdateMouse();

    
    const bool frameHooked = FrameHook && FrameHook();

    if (frameHooked)
    {
        // the hook stepped the game itself
    }
    else if (asyncGameUpdate)
    {
        ZoneScopedN("GameUpdate (Async)");

        GameUpdateSingleThreadPool->QueueJob([this]()
            {
                ZoneScopedN("GameUpdate Worker Job");
                tracy::SetThreadName("Game Thread");
                GameUpdate();
            });
    }
    else
    {
        ZoneScopedN("GameUpdate (Sync)");
        GameUpdate();

        FinishFrame();

    }

    Render();

    FinishRender();

    if (asyncGameUpdate && frameHooked == false)
    {
        ZoneScopedN("Wait GameUpdate Jobs");
        GameUpdateSingleThreadPool->WaitForFinish();

        FinishFrame();
    }



    Time::Update();

    if (LoadingFrames > 0)
    {

        Time::GameTime -= Time::DeltaTime;//like it didn't happen
        Time::DeltaTimeFNoTimeScale = Time::DeltaTime = Time::DeltaTimeF = 0.0001; //making it extreamely slow, but not 0, since some stuff might try to divide by delta time

    }

    if (Input::GetAction("fullscreen")->Pressed())
    {
        ToggleFullscreen();

        //Level::OpenLevel("GameData/Maps/test.map");

    }

    if (LoadingFrames == 2)
    {
        AssetRegistry::EndLevelLoad();
        UiPreload::Arm();   // from here on a UI file read outside a preload is a lazy load
    }

    TickBakeMapFiles(LoadingFrames > 0);

    frame++;

}

void EngineMain::SimulateGameTick()
{

	float fixedDeltaTime = 1.0f / 10.0f;

	Time::DeltaTimeF = fixedDeltaTime;
	Time::DeltaTime = (double)fixedDeltaTime;
	Time::DeltaTimeFNoTimeScale = fixedDeltaTime;
	Time::GameTime += fixedDeltaTime;
	Time::GameTimeNoPause += fixedDeltaTime;
    
	SimulatingGameTicks = true;

	GameUpdate();

    SimulatingGameTicks = false;

}

void EngineMain::SimulateGameTicksForTime(float timeToSimulate)
{

    Input::ReleaseAllActions();

    LoadingScreenSystem::Progress = 0.0f;
    LoadingScreenSystem::Draw();

    Logger::Log("Simulating Seconds: " + to_string(timeToSimulate));

    const float lowDt = 1.0f / 5.0f;
    const float highDt = 1.0f / 20.0f;
    const float highPrecisionTime = 10.0f;

    SimulatingGameTicks = true;

    Camera::position = vec3(0, -1000000, 0);
    Camera::rotation = MathHelper::FindLookAtRotation(vec3(), vec3(0, -100, 0));

	FinishFrame();

    // -----------------------------
    // Tick count calculation
    // -----------------------------
    float lowPrecisionTime =
        std::max(0.0f, timeToSimulate - highPrecisionTime);

    int lowPrecisionTicks = (int)(lowPrecisionTime / lowDt);
    int highPrecisionTicks = (int)(
        (timeToSimulate - lowPrecisionTicks * lowDt) / highDt
        );

    int totalTicks = lowPrecisionTicks + highPrecisionTicks;

    // -----------------------------
    // Low precision phase
    // -----------------------------
    Time::DeltaTimeF = lowDt;
    Time::DeltaTime = (double)lowDt;
    Time::DeltaTimeFNoTimeScale = lowDt;


    Entity* player = Level::Current->FindEntityWithName("player");

    vec3 oldPlayerPosition = vec3();

    vec3 farAwayPosition = vec3(100000, 1000000, 1000000);

    if (player)
    {

        oldPlayerPosition = player->Position;

        player->Teleport(farAwayPosition);

        player->Update();
        player->AsyncUpdate();
        player->LateUpdate();

    }


	int onePercentTicks = glm::max(1, totalTicks / 200);

    for (int i = 0; i < lowPrecisionTicks; i++)
    {
        Time::GameTime += lowDt;
        Time::GameTimeNoPause += lowDt;
        GameUpdate();
        Level::Current->RemovePendingEntities();
        Level::Current->MemoryCleanPendingEntities();
        frame++;
        if (i % onePercentTicks == 0)
        {
            LoadingScreenSystem::Progress =
                (float)i / (float)totalTicks;
            LoadingScreenSystem::Draw();
        }
    }

    // -----------------------------
    // High precision phase (last 10s)
    // -----------------------------
    Time::DeltaTimeF = highDt;
    Time::DeltaTime = (double)highDt;
    Time::DeltaTimeFNoTimeScale = highDt;
    SimulatingPreciseGameTicks = true;
    for (int i = 0; i < highPrecisionTicks; i++)
    {
        Time::GameTime += highDt;
        Time::GameTimeNoPause += highDt;
        GameUpdate();
        Level::Current->RemovePendingEntities();
        Level::Current->MemoryCleanPendingEntities();

		frame++;

        if (i % 10 == 0)
        {
            LoadingScreenSystem::Progress =
                (float)(lowPrecisionTicks + i) / (float)totalTicks;
            LoadingScreenSystem::Draw();
        }
    }
    SimulatingPreciseGameTicks = false;
    if (player)
    {
        player->Teleport(oldPlayerPosition);

    }

    FinishFrame();

    SimulatingGameTicks = false;
    LoadingFrames = 5;
}


void EngineMain::SimulateGameTicksForTimeCombinedPrecision(float timeToSimulate)
{


    const float highPrecissionSimulationTime = 10;

    float timeToSimulateHighPrecission = glm::min(highPrecissionSimulationTime, timeToSimulate);

    float timeToSimulateLowPrecission = glm::clamp(timeToSimulate - timeToSimulateHighPrecission, 0.f, 1000000.f);

	SimulateGameTicksForTime(timeToSimulateLowPrecission);
	SimulateGameTicksForTime(timeToSimulateHighPrecission);

}


void EngineMain::GameUpdate()
{
    ZoneScopedN("GameUpdate");

    UiSystem::NoteGameThread();

    {
        ZoneScopedN("Physics");
        if (Paused == false)
        {
            SkeletalMesh::StepRagdolls(Time::DeltaTimeF);
            Physics::Simulate();
        }
    }

    {
        ZoneScopedN("Physics Debug");
        Physics::UpdateDebugDraw();
    }

    {
        ZoneScopedN("Level Physics");
        Level::Current->UpdatePhysics();
    }

    {
        ZoneScopedN("AI Perception");
        AiPerceptionSystem::Update();
    }

    {
        ZoneScopedN("ECS PreUpdate");
        EcsScheduler::RunTickGroup(TickGroup::PreUpdate, EcsWorld::Registry(), Time::DeltaTimeF, Paused);
    }

    {
        ZoneScopedN("Level Update");
        Level::Current->Update(Paused);
    }

    {
        ZoneScopedN("ECS PostUpdate");
        EcsScheduler::RunTickGroup(TickGroup::PostUpdate, EcsWorld::Registry(), Time::DeltaTimeF, Paused);
    }

    {
        ZoneScopedN("Async Update");
        Level::Current->AsyncUpdate(Paused);
    }

    {
        ZoneScopedN("ECS PostAsyncUpdate");
        EcsScheduler::RunTickGroup(TickGroup::PostAsyncUpdate, EcsWorld::Registry(), Time::DeltaTimeF, Paused);
    }

    {
        ZoneScopedN("Late Update");
        Level::Current->LateUpdate(Paused);
    }

    {
        ZoneScopedN("ECS PostLateUpdate");
        EcsScheduler::RunTickGroup(TickGroup::PostLateUpdate, EcsWorld::Registry(), Time::DeltaTimeF, Paused);
    }

    {
        ZoneScopedN("AnalyticsSystem Update");
        AnalyticsSystem::Get().Tick(Time::GameTime);
    }

    {
        ZoneScopedN("NetworkManager Update");

        NetworkManager::Tick(Time::DeltaTimeF);
        Level::Current->AddPendingLevelObjects();
        Level::Current->RemovePendingEntities();

    }

    {
        ZoneScopedN("Pre Finalize");
        Level::Current->PreFinalize();
    }

    if (!SimulatingGameTicks)
    {
        ZoneScopedN("Audio");
        SoundManager::Update();
    }
}


void EngineMain::Render()
{

    ZoneScopedN("Render");

    // Budgeted, time-limited - see AssetRegistry.h. Has to run before
    // anything below touches bgfx, since this is the only place lazily
    // loaded textures/meshes actually get uploaded.
    AssetRegistry::ProcessPendingUploads(AssetRegistry::UploadBudgetMs);

    // The UI is laid out and recorded in UI units (GetScaledUiHeight tall, whatever UiResolutionScale is). Only the render target
    // follows the scale: the pass projects UI units onto it, and everything that measures in pixels reads UiGpu::RenderScale().
    const float uiRenderScale = UiGpu::MainRenderScale();
    ivec2 uiResolution = ivec2(
        std::max(1, (int)std::lround(UiManager::GetScaledUiHeight() * Camera::AspectRatio * uiRenderScale)),
        std::max(1, (int)std::lround(UiManager::GetScaledUiHeight() * uiRenderScale))
    );

    /* ============================================================
       CREATE / RESIZE UI RENDER TARGET
       ============================================================ */

    if (UiFrameBuffer == nullptr)
    {
        UiFrameBuffer = new Framebuffer();
        UiRenderTexture = new RenderTexture(
            uiResolution.x,
            uiResolution.y,
            TextureFormat::RGBA8);
        UiRenderTextureStencil = new RenderTexture(uiResolution.x,
            uiResolution.y, TextureFormat::Depth24Stencil8);

        UiFrameBuffer->attachColor(UiRenderTexture);
        UiFrameBuffer->attachDepth(UiRenderTextureStencil);
    }

    if (UiRenderTexture->width() != (uint32_t)uiResolution.x ||
        UiRenderTexture->height() != (uint32_t)uiResolution.y)
    {
        UiRenderTexture->resize(uiResolution.x, uiResolution.y);
        UiRenderTextureStencil->resize(uiResolution.x, uiResolution.y);

        // Textures got new handles — rebuild the framebuffer against them
        UiFrameBuffer->attachColor(UiRenderTexture);        // ← FIX 1
        UiFrameBuffer->attachDepth(UiRenderTextureStencil);
    }

	if (FinalFrameRenderTexture == nullptr || FinalFrameRenderTexture->height() != (uint32_t)ScreenSize.y || FinalFrameRenderTexture->width() != (uint32_t)ScreenSize.x)
	{
		if (FinalFrameRenderTexture)
			delete FinalFrameRenderTexture;
		FinalFrameRenderTexture = new RenderTexture(
			ScreenSize.x,
			ScreenSize.y,
			TextureFormat::RGBA8);
	}

    /* ============================================================
       WORLD PASS — RenderLevel manages its own view IDs internally
       ============================================================ */

    {
        ZoneScopedN("World Render");
        UiSceneViews::RenderAll();   // 3D scene views of the UI: their targets are drawn before everything that samples them
        MainRenderer->RenderLevel(Level::Current, FinalFrameRenderTexture->frameBufferHandle());

        bgfx::setViewRect(ViewIdManager::GetCurrentId(), 0, 0,
            (uint16_t)ScreenSize.x,
            (uint16_t)ScreenSize.y);
        //bgfx::setViewFrameBuffer(ViewIdManager::GetCurrentId(), FinalFrameRenderTexture->frameBufferHandle());

        /* UI PASS → transparent RT. After the scene, so backdrop-filter can blur the scene colour; the pass takes the next view. */
        {
        ViewIdManager::GiveNextId();

        ZoneScopedN("UI Pass");

        UiFrameBuffer->bind();
        bgfx::setViewMode(ViewIdManager::GetCurrentId(), bgfx::ViewMode::Sequential);
        bgfx::setViewClear(ViewIdManager::GetCurrentId(),
            BGFX_CLEAR_COLOR | BGFX_CLEAR_STENCIL,
            0x00000000, // transparent black
            1.0f, 0);   // stencil cleared to 0

        BgfxStateManager::Reset();
        BgfxStateManager::SetDepthTest(BgfxStateManager::DepthTest::Always);
        BgfxStateManager::SetWriteDepth(false);
        BgfxStateManager::SetBlend(BgfxStateManager::Blend::Premultiplied);

        bgfx::touch(ViewIdManager::GetCurrentId());
        UiLayers::SetScene(FinalFrameRenderTexture->textureHandle(), static_cast<int>(ScreenSize.x), static_cast<int>(ScreenSize.y));
        UiRenderer::BeginPass();
        {
            ZoneScopedN("Viewport Draw");
            Viewport.Draw();
            UiElement::DrawingLate = true;
        }
        {
            ZoneScopedN("Late UI");
            for (auto elem : UiElement::pendingLateDrawElements)
            {
                elem->Draw();
            }
        }

        UiDragDrop::DrawGhost();   // the dragged element's ghost, over everything

        UiElement::DrawingLate = false;
        UiElement::pendingLateDrawElements.clear();

        if (UiPainterTestCard::Enabled())
            UiPainterTestCard::Draw();

        UiRenderer::EndPass(ViewIdManager::GetCurrentId());
        UiRenderer::EndFrame();
        UiLayers::ClearScene();

        UiFrameBuffer->unbind();
    }


        ViewIdManager::GiveNextId();

		bgfx::setViewFrameBuffer(ViewIdManager::GetCurrentId(), BGFX_INVALID_HANDLE);
		bgfx::setViewRect(ViewIdManager::GetCurrentId(), 0, 0,
			(uint16_t)ScreenSize.x,
			(uint16_t)ScreenSize.y);

        auto copyShader = MainRenderer->copyShader;

		copyShader->SetTexture("screenTexture", FinalFrameRenderTexture->textureHandle());
        BgfxStateManager::Reset();
        BgfxStateManager::SetDepthTest(BgfxStateManager::DepthTest::Always);
        BgfxStateManager::Apply();
		MainRenderer->RenderFullscreenQuad(copyShader);
    }

    /* ============================================================
       COMPOSITE UI OVER SCENE → swapchain (view 0)
       ============================================================ */
    {

        ZoneScopedN("Composite UI Pass");



        auto compositeShader = ShaderManager::GetShaderProgram(
            "vs_fullscreen",
            "fs_fxaa_simple"
        );

        compositeShader->SetTexture("screenTexture", UiRenderTexture->textureHandle());
        compositeShader->SetUniform("screenSize",
            vec2((float)ScreenSize.x, (float)ScreenSize.y));

        // Premultiplied-alpha blend: RGB = src*1 + dst*(1-srcA)
        BgfxStateManager::Reset();
        BgfxStateManager::SetDepthTest(BgfxStateManager::DepthTest::Always);
        BgfxStateManager::SetBlend(BgfxStateManager::Blend::Premultiplied);
        BgfxStateManager::Apply();

        MainRenderer->RenderFullscreenQuad(compositeShader);

    }

    {

		ZoneScopedN("Debug UI");

        if (DebugUiEnabled)
        {
            Level::Current->DevUiUpdate();

            if (GameUpdateSingleThreadPool)
            {
                GameUpdateSingleThreadPool->WaitForFinish();
            }

            bool open = true;

            if (Paused)
            {
                Console::Get().Draw("Console", &open);
                ResourceStatistics::Instance().renderImGui();
            }

#if UI_EDITOR_ENABLED
            UiEditor::Instance().UpdatePicking(); // before Draw(), so a pick-click this frame is reflected immediately
            UiEditor::Instance().Draw();
#endif

            NetworkManager::DrawDebugUi();

            RenderImGui();
        }
    }

    if (LoadingFrames > 0)
    {
        if (AssetRegistry::HasPendingWork() == false)
        {
            LoadingFrames--;
        }
        else
        {
            Logger::Log("");
        }

		ViewIdManager::GiveNextId();

        LoadingScreenSystem::Draw();
        LoadingScreenSystem::Draw();//2nd draw to tempororaly fix problem of game frame showing when loading finishes.

        return;
    }

    {

		ZoneScopedN("Present");

        Screenshot::BeforePresent(Time::GameTimeNoPause, Arguments);
        UiRenderer::OnBeforeBgfxFrame();
        Screenshot::AfterPresent(bgfx::frame());
        ViewIdManager::Reset();
        RenderCameraManager::Clear();
    }
}

void EngineMain::ForceUpdateScreenSize()
{
    int w, h;

    SDL_GetWindowSize(Window, &w, &h);


    ScreenSize.x = w;
    ScreenSize.y = h;

#if __EMSCRIPTEN__

    int width, height;

    EMSCRIPTEN_RESULT result = emscripten_get_canvas_element_size("#canvas", &width, &height);

    if (result == EMSCRIPTEN_RESULT_SUCCESS)
    {
        ScreenSize = ivec2(width, height);
    }
	else
	{
		Logger::Warning("failed to get screen resolution");
	}

#else

#endif // __EMSCRIPTEN__


    
}

void EngineMain::FinishRender()
{



}
