#pragma once
#include <functional>
#include <memory>
#include <string>
#include <typeinfo>
#include <vector>

class UiElement;

// Preloading of UI (Docs/UI/Rework/P9_PRELOAD.md). The engine loads everything a level uses while the level loads, so UI does too:
// a page, its style sheets, images, sounds, models and fonts are read inside the load window, never on the frame they are first needed.
//
// What a developer writes: one line per page that something opens later, in the LoadAssets of whatever opens it
//     UiPreload::Page("ui/inventory.xml");        // a markup page: everything it leads to is loaded, nothing else is built
//     UiPreload::Native<UiCrosshair>();            // a native (C++) element class that is built later
// Pages named through an engine API (UiMenus::PauseMenu = ..., KitSettingsMenu::RegisterTab, UiHost::AddHud, loading screens,
// world panels) are preloaded by the API itself.
namespace UiPreload
{
    enum class Kind { Document, Image, Font, Sound, Model, Video, Texture, Count };
    const char* KindName(Kind kind);

    // Preloads a markup page: the closure of everything its files name (documents, imports, style sheets with every state's url(),
    // images, sounds, models, pushed pages and the pages those open), then one inert build of the page itself (style, layout and
    // paint into a scratch tree, so the real pipeline loads what no file names: glyphs, rasterised drawings). Safe to call from any
    // thread (other threads queue it for the main thread) and any number of times (one level load does the work once).
    void Page(const std::string& path);

    // A native element class that is built later (a crosshair, a debuff icon): a throwaway instance is built, every asset its draw
    // would fetch is loaded (UiElement::PreloadAssets), and the instance is destroyed.
    void NativeInstance(const char* className, std::function<std::shared_ptr<UiElement>()> make);
    template <class T> void Native() { NativeInstance(typeid(T).name(), []() -> std::shared_ptr<UiElement> { return std::make_shared<T>(); }); }

    // Images that data picks at runtime, which no page names (the icon of a bound key, a weapon icon by name): the whole set, loaded
    // the way an image element loads them. `group` names the set (one level load loads it once).
    void Images(const std::string& group, const std::vector<std::string>& paths);

    // PreloadAssets over a native element tree (a world panel's content, the viewport at the end of a level load).
    void Tree(UiElement& root);

    // A setting that holds the path of a page the engine opens later (UiMenus::PauseMenu): assigning a path preloads the page, so game
    // code only names it. Reads as a std::string.
    class PagePath
    {
    public:
        PagePath() = default;
        PagePath(const char* initial) : m_path(initial) {}   // an initial value is not preloaded (the engine preloads its own pages)
        PagePath& operator=(const std::string& path);
        PagePath& operator=(const char* path) { return *this = std::string(path); }
        operator const std::string&() const { return m_path; }
        bool empty() const { return m_path.empty(); }
    private:
        std::string m_path;
    };

    // The entity (or system) whose LoadAssets is running: named in the report of a lazy load, and its page requests preload.
    class Owner
    {
    public:
        explicit Owner(const std::string& name);
        ~Owner();
        Owner(const Owner&) = delete;
        Owner& operator=(const Owner&) = delete;
    private:
        std::string m_previous;
    };

    // While one is alive the thread is preloading: loaders record what they read instead of reporting a lazy load. An inert scope
    // (the default) also builds markup without game code: no code-behind class is constructed. A scope that is not inert is for
    // tooling that builds real pages (hot reload) and must not be reported.
    class Scope
    {
    public:
        explicit Scope(bool inert = true);
        ~Scope();
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;
    private:
        bool m_inert;
    };
    bool InScope();   // the calling thread is preloading
    bool IsInert();   // the calling thread builds markup without code-behind classes

    // ── engine side ───────────────────────────────────────────────────────────────────────────────────────────────
    // A page path was handed to an API (UiHost::AddHud, UiMenus::PauseMenu, ...): preloads it when that happens in a level load or
    // an owner's LoadAssets.
    void NoteRequest(const std::string& path);
    // A native element tree was handed to an API that shows it later (a world panel's content): the same, for native elements.
    void NoteTree(const std::shared_ptr<UiElement>& root);
    // A loader is about to read `path` because it was not cached. Inside a preload or a level load it is recorded; anywhere else it
    // is a lazy load: counted, logged once per path with the owner (an error with -ui_strict_preload).
    void NoteLoad(Kind kind, const std::string& path);
    // The same for a registry texture or video an element is about to fetch on its first draw: only a file that is not in the cache
    // yet is a load, a cache hit (preloaded, or loaded by the game's own LoadAssets) is not.
    void NoteTexture(const std::string& path);
    void NoteVideo(const std::string& path);

    void BeginEpoch();        // a new level starts to load: what was preloaded for the previous level is forgotten (assets were freed)
    void Arm();               // the first level finished loading: from here on a load outside a preload is lazy
    void ProcessQueue();      // main thread: runs what other threads asked for
    void WarmFonts();         // glyphs of Basic Latin, digits and the language's strings for every face (once per face and language)
    void Invalidate(const std::string& path);   // hot reload: the page's closure and inert build are done again
    void InvalidateAll();     // language change

    // Diagnostics (tests and the console).
    int LazyCount();
    int LazyCount(Kind kind);
    void ResetLazy();
    bool Strict();
    bool Disabled();          // -ui_no_preload: nothing is preloaded and no warm frame runs (to measure the preload, or to bisect a problem)
    void RegisterCommands();  // console and test-runner commands; from UiSystem::Init
}
