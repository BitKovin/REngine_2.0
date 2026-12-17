#include "UiPreload.h"

#include <AssetRegistry.h>
#include <Console/Console.h>
#include <EngineMain.h>
#include <Localization/Localisation.h>
#include <Logger.hpp>
#include <SoundSystem/SoundManager.hpp>
#include <UI/Elements/UiElem.h>
#include <UI/Markup/UiDocument.h>
#include <UI/Markup/UiMarkupLog.h>
#include <UI/Markup/UiTagRegistry.h>
#include <UI/Menus/UiActions.h>
#include <UI/Render/UiFontLibrary.h>
#include <UI/Render/UiImageAtlas.h>
#include <UI/Render/UiTextLayout.h>
#include <UI/Test/UiTestRunner.h>
#include <UI/UiElement.h>
#include <UI/UiImage.hpp>
#include <UI/UiSystem.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>
#include <vector>

namespace
{
    constexpr int kKinds = static_cast<int>(UiPreload::Kind::Count);
    constexpr int kLoggedLazyLoads = 40;   // the first lazy loads are named in the log; the counter keeps counting

    // Everything one page leads to: files named by its documents, style sheets and actions, transitively.
    struct List
    {
        std::vector<std::string> Items;
        std::set<std::string> Seen;
        void Add(const std::string& value)
        {
            if (!value.empty() && Seen.insert(value).second)
                Items.push_back(value);
        }
    };
    struct Leaves
    {
        List Pages;        // layout documents (each gets an inert build)
        List Documents;    // every parsed document, components included
        List Sheets;
        List Images, Sounds, Models, Videos;
    };

    std::mutex g_mutex;
    std::set<std::string> g_known;                  // paths read inside a preload or a level load this epoch: a later cache hit is not a load
    std::set<std::string> g_reported;               // paths already reported lazy (once each; a test resets this)
    std::set<std::string> g_pagesDone;              // pages (and native classes) preloaded this epoch
    std::set<std::string> g_requested;              // every page ever requested (hot reload runs them again)
    std::set<std::string> g_inertDone;              // pages whose inert build ran: atlas pages and glyphs stay resident
    std::map<std::string, std::shared_ptr<Leaves>> g_leaves;   // closure per page; documents stay cached for the process
    std::vector<std::function<void()>> g_queue;     // requests from other threads
    std::atomic<int> g_lazy[kKinds] = {};
    std::atomic<int> g_lazyTotal{ 0 };
    std::atomic<int> g_logged{ 0 };
    std::atomic<bool> g_armed{ false };
    thread_local int t_depth = 0;     // scopes open on this thread
    thread_local int t_inert = 0;     // of those, the inert ones
    thread_local std::string t_owner;

    bool OnMainThread() { return UiSystem::IsInitialised() && std::this_thread::get_id() == UiSystem::MainThread(); }

    void Enqueue(std::function<void()> job)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_queue.push_back(std::move(job));
    }

    std::string Lower(std::string s)
    {
        for (char& c : s)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    }

    // ── what a file name is ─────────────────────────────────────────────────────────────────────────────────────
    enum class PathKind { None, Image, Sound, Model, Video, Layout, Sheet };

    PathKind KindOfPath(const std::string& value)
    {
        if (value.empty() || value.find_first_of("{$(;\n\t<>|") != std::string::npos)
            return PathKind::None;
        const size_t dot = value.rfind('.');
        if (dot == std::string::npos || value.size() - dot > 6)
            return PathKind::None;
        const std::string ext = Lower(value.substr(dot + 1));
        for (const char* e : { "png", "jpg", "jpeg", "tga", "bmp", "svg", "dds", "ktx", "webp", "gif" })
            if (ext == e) return PathKind::Image;
        for (const char* e : { "wav", "ogg", "mp3", "flac" })
            if (ext == e) return PathKind::Sound;
        for (const char* e : { "glb", "gltf", "fbx", "obj" })
            if (ext == e) return PathKind::Model;
        for (const char* e : { "mp4", "webm", "ogv", "mov", "avi" })
            if (ext == e) return PathKind::Video;
        if (ext == "xml") return PathKind::Layout;
        if (ext == "css") return PathKind::Sheet;
        return PathKind::None;
    }

    // ── static closure ──────────────────────────────────────────────────────────────────────────────────────────
    void CollectDocument(const std::string& path, Leaves& out);
    void CollectSheetFile(const std::string& path, Leaves& out);

    void AddPath(PathKind kind, const std::string& value, Leaves& out)
    {
        switch (kind)
        {
        case PathKind::Image: out.Images.Add(value); break;
        case PathKind::Sound: out.Sounds.Add(value); break;
        case PathKind::Model: out.Models.Add(value); break;
        case PathKind::Video: out.Videos.Add(value); break;
        case PathKind::Layout: CollectDocument(UiActions::NormalizeLayoutPath(value), out); break;
        case PathKind::Sheet: CollectSheetFile(value, out); break;
        case PathKind::None: break;
        }
    }

    // url(...) of any property, and the string of sound-enter / sound-exit: every state's files, whether a selector matches now or not.
    void CollectDeclarations(const std::vector<UiCssDeclaration>& declarations, Leaves& out)
    {
        for (const UiCssDeclaration& decl : declarations)
        {
            const bool soundProperty = decl.Name == "sound-enter" || decl.Name == "sound-exit";
            for (size_t i = 0; i < decl.Value.size(); ++i)
            {
                const UiCssToken& t = decl.Value[i];
                if (t.Type == UiCssTok::Url)
                    AddPath(KindOfPath(t.Text), t.Text, out);
                else if (t.Type == UiCssTok::Function && Lower(t.Text) == "url")
                {
                    for (size_t j = i + 1; j < decl.Value.size(); ++j)
                        if (decl.Value[j].Type == UiCssTok::String)
                        {
                            AddPath(KindOfPath(decl.Value[j].Text), decl.Value[j].Text, out);
                            break;
                        }
                }
                else if (soundProperty && t.Type == UiCssTok::String && KindOfPath(t.Text) == PathKind::Sound)
                    out.Sounds.Add(t.Text);
            }
        }
    }

    void CollectSheet(const UiStyleSheet& sheet, Leaves& out)
    {
        for (const UiCssRule& rule : sheet.Rules)
            CollectDeclarations(rule.Declarations, out);
        for (const UiKeyframes& frames : sheet.Keyframes)
            for (const UiKeyframeStop& stop : frames.Stops)
                CollectDeclarations(stop.Declarations, out);
        for (const std::string& import : sheet.Imports)
            CollectSheetFile(import, out);
    }

    void CollectSheetFile(const std::string& path, Leaves& out)
    {
        if (!out.Sheets.Seen.insert(path).second)
            return;
        out.Sheets.Items.push_back(path);
        if (auto sheet = UiStyleSheetCache::Get(path))
            CollectSheet(*sheet, out);
    }

    // The files an event attribute names: Push('a.xml'); PlaySound('click.wav'). Which actions take a file is the action table's say.
    void CollectActions(const std::string& text, Leaves& out)
    {
        std::vector<UiActionCall> calls;
        std::string error;
        if (!UiActions::Parse(text, calls, error))
            return;
        for (const UiActionCall& call : calls)
            for (const UiActionInfo& info : UiActions::Builtins())
                if (info.Name == call.Name && info.Path != UiActionPath::None && !call.Args.empty())
                {
                    if (info.Path == UiActionPath::Layout)
                        CollectDocument(UiActions::NormalizeLayoutPath(call.Args[0]), out);
                    else if (info.Path == UiActionPath::Sound && call.Args[0].rfind("event:", 0) != 0)
                        out.Sounds.Add(call.Args[0]);
                }
    }

    bool IsPathAttribute(const UiTagRegistry::TagInfo* info, const UiComponentDef* component, const std::string& name)
    {
        for (const UiTagRegistry::AttributeInfo& a : UiTagRegistry::StandardAttributes())
            if (a.Name == name)
                return a.Type == "path" || a.Type == "asset";
        if (info != nullptr)
            for (const UiTagRegistry::AttributeInfo& a : info->Attributes)
                if (a.Name == name)
                    return a.Type == "path" || a.Type == "asset";
        if (component != nullptr)
            for (const auto& param : component->Params)
                if (param.first == name)
                    return true;
        return false;
    }

    const UiTagRegistry::TagInfo* FindInfo(const std::string& tag)
    {
        for (const UiTagRegistry::TagInfo& info : UiTagRegistry::BuiltinInfos())
            if (info.Name == tag)
                return &info;
        return nullptr;
    }

    void CollectNode(const UiNodeDef& node, const UiDocumentDef& def, Leaves& out)
    {
        const UiTagRegistry::TagInfo* info = FindInfo(node.Tag);
        const UiComponentDef* component = nullptr;
        if (info == nullptr)
        {
            const auto snippet = def.Snippets.find(node.Tag);
            component = snippet != def.Snippets.end() ? &snippet->second : UiComponentRegistry::Find(node.Tag);
            if (component != nullptr && snippet == def.Snippets.end())
                CollectDocument(component->File, out);   // a global component brings its own document
        }
        for (const auto& [name, value] : node.Attributes)
        {
            if (name == "style")
                CollectDeclarations(UiParseDeclarationList(value, def.Path, node.Line, node.Col), out);
            else if (name.size() > 2 && name[0] == 'o' && name[1] == 'n')
                CollectActions(value, out);
            else if (IsPathAttribute(info, component, name))
                AddPath(KindOfPath(value), value, out);
        }
        for (const UiNodeDef& child : node.Children)
            CollectNode(child, def, out);
    }

    void CollectDocument(const std::string& path, Leaves& out)
    {
        if (path.empty() || !out.Documents.Seen.insert(path).second)
            return;
        const std::shared_ptr<UiDocumentDef> def = UiDocumentCache_Get(path);
        if (!def)
            return;
        out.Documents.Items.push_back(path);
        if (!def->Component)
            out.Pages.Add(path);
        for (const auto& sheet : def->Sheets)
            if (sheet)
                CollectSheet(*sheet, out);
        for (const std::string& import : def->Imports)
            CollectDocument(import, out);
        CollectNode(def->Top, *def, out);
        for (const auto& [tag, snippet] : def->Snippets)
        {
            CollectNode(snippet.Body, *def, out);
            for (const auto& param : snippet.Params)
                AddPath(KindOfPath(param.second), param.second, out);
        }
        if (def->Component)
            for (const auto& param : def->Component->Params)
                AddPath(KindOfPath(param.second), param.second, out);
    }

    std::shared_ptr<Leaves> ClosureOf(const std::string& path)
    {
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            const auto it = g_leaves.find(path);
            if (it != g_leaves.end())
                return it->second;
        }
        auto leaves = std::make_shared<Leaves>();
        CollectDocument(path, *leaves);
        std::lock_guard<std::mutex> lock(g_mutex);
        g_leaves[path] = leaves;
        return leaves;
    }

    // An image the way UiElemImage asks for it: the atlas first, and the asset registry's texture when the atlas cannot decode it.
    void LoadImage(const std::string& path)
    {
        const UiAtlasImage image = UiImageAtlas::Get(path);
        if (image.Valid)
            return;
        UiPreload::NoteLoad(UiPreload::Kind::Texture, path);
        AssetRegistry::GetTextureFromFile(path, AssetLoadTier::VisualImmediately);
    }

    // Reads every leaf through the loader the element would use, so the file lands where the real load puts it.
    void LoadLeaves(const Leaves& leaves)
    {
        for (const std::string& path : leaves.Images.Items)
            LoadImage(path);
        for (const std::string& path : leaves.Sounds.Items)
        {
            UiPreload::NoteLoad(UiPreload::Kind::Sound, path);
            SoundManager::LoadOrGetSoundFileBuffer(path);
        }
        for (const std::string& path : leaves.Models.Items)
        {
            UiPreload::NoteLoad(UiPreload::Kind::Model, path);
            AssetRegistry::GetSkinnedModelFromFile(path, AssetLoadTier::Visual);
        }
        for (const std::string& path : leaves.Videos.Items)
        {
            UiPreload::NoteLoad(UiPreload::Kind::Video, path);
            AssetRegistry::GetVideoFromFile(path);
        }
    }

    // One style + layout + paint pass over an inert build of the page: loads what no file names (glyphs, drawings at the size they
    // are shown, the textures of a model). Nothing is registered, no handler runs, no code-behind class is constructed.
    void InertBuild(const std::string& path)
    {
        std::shared_ptr<UiElem> root = UiElem::LoadNested(path);
        if (root)
            UiSystem::PreloadPass(*root);
    }

    void RunPage(const std::string& path)
    {
        if (UiPreload::Disabled())
            return;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            g_requested.insert(path);
            if (!g_pagesDone.insert(path).second)
                return;
        }
        UiPreload::Scope scope;
        const std::shared_ptr<Leaves> leaves = ClosureOf(path);
        LoadLeaves(*leaves);
        for (const std::string& page : leaves->Pages.Items)
        {
            bool first;
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                first = g_inertDone.insert(page).second;
            }
            if (first)
                InertBuild(page);
        }
        UiPreload::WarmFonts();
        Logger::Log("[UiPreload] %s: %d documents, %d pages, %d images, %d sounds, %d models, %d videos", path.c_str(), (int)leaves->Documents.Items.size(),
                    (int)leaves->Pages.Items.size(), (int)leaves->Images.Items.size(), (int)leaves->Sounds.Items.size(), (int)leaves->Models.Items.size(),
                    (int)leaves->Videos.Items.size());
    }

    // ── test runner and console ─────────────────────────────────────────────────────────────────────────────────
    bool Compare(double actual, const std::string& op, double wanted)
    {
        if (op == "==") return actual == wanted;
        if (op == "!=") return actual != wanted;
        if (op == "<") return actual < wanted;
        if (op == "<=") return actual <= wanted;
        if (op == ">") return actual > wanted;
        if (op == ">=") return actual >= wanted;
        return false;
    }

    // expect_lazy_loads <op> <n> [kind]
    bool TestExpectLazy(const std::string& args, std::string& error)
    {
        std::istringstream in(args);
        std::string op, number, kindName;
        in >> op >> number >> kindName;
        if (op.empty() || number.empty()) { error = "usage: expect_lazy_loads <op> <n> [document|image|font|sound|model|video|texture]"; return false; }
        int actual = UiPreload::LazyCount();
        if (!kindName.empty())
        {
            bool found = false;
            for (int k = 0; k < kKinds; ++k)
                if (kindName == UiPreload::KindName(static_cast<UiPreload::Kind>(k)))
                {
                    actual = UiPreload::LazyCount(static_cast<UiPreload::Kind>(k));
                    found = true;
                }
            if (!found) { error = "unknown kind '" + kindName + "'"; return false; }
        }
        if (!Compare(actual, op, std::atof(number.c_str())))
        {
            error = "expect_lazy_loads " + kindName + ": " + std::to_string(actual) + " lazy loads, expected " + op + " " + number + " (the log names them: [UI-LAZY])";
            return false;
        }
        return true;
    }

    bool TestResetLazy(const std::string&, std::string&)
    {
        UiPreload::ResetLazy();
        return true;
    }

    // Appends "Tag#id(children...)" of every UiElem below `node`: the shape of a built tree, compared between the two builds.
    void Describe(UiElement& node, std::string& out)
    {
        if (UiElem::IsElem(&node))
        {
            const UiElem& elem = static_cast<UiElem&>(node);
            out += elem.TagName + "#" + elem.Id;
        }
        out += "(";
        const std::vector<std::shared_ptr<UiElement>> children = node.children;
        for (const std::shared_ptr<UiElement>& child : children)
            if (child)
                Describe(*child, out);
        out += ")";
    }

    // expect_inert_match <page>: the scratch build that Page paints has the same elements and ids as the real build of the same document
    // (a page with a code-behind class adds elements from code, so use a page without one).
    bool TestExpectInertMatch(const std::string& args, std::string& error)
    {
        std::istringstream in(args);
        std::string page;
        in >> page;
        if (page.empty()) { error = "usage: expect_inert_match <page>"; return false; }
        page = UiActions::NormalizeLayoutPath(page);
        std::string inert, real;
        {
            UiPreload::Scope scope;
            const std::shared_ptr<UiElem> root = UiElem::LoadNested(page);
            if (!root) { error = "the page did not build (inert): " + page; return false; }
            Describe(*root, inert);
        }
        {
            UiPreload::Scope scope(false);
            const std::shared_ptr<UiElem> root = UiElem::LoadNested(page);
            if (!root) { error = "the page did not build: " + page; return false; }
            Describe(*root, real);
        }
        if (inert != real)
        {
            error = "inert build differs from the real build of " + page + "\n  inert: " + inert + "\n  real:  " + real;
            return false;
        }
        return true;
    }

    void CmdPreload(const std::vector<std::string>& args)
    {
        if (args.empty()) { Logger::Log("usage: ui_preload <page>"); return; }
        UiPreload::Page(args[0]);
    }

    void CmdDump(const std::vector<std::string>& args)
    {
        if (args.empty()) { Logger::Log("usage: ui_preload_dump <page>"); return; }
        const std::string path = UiActions::NormalizeLayoutPath(args[0]);
        UiPreload::Scope scope;
        const std::shared_ptr<Leaves> leaves = ClosureOf(path);
        auto print = [](const char* title, const List& list) {
            Logger::Log("  %s (%d)", title, (int)list.Items.size());
            for (const std::string& item : list.Items)
                Logger::Log("    %s", item.c_str());
        };
        Logger::Log("[UiPreload] closure of %s", path.c_str());
        print("documents", leaves->Documents);
        print("pages", leaves->Pages);
        print("sheets", leaves->Sheets);
        print("images", leaves->Images);
        print("sounds", leaves->Sounds);
        print("models", leaves->Models);
        print("videos", leaves->Videos);
    }

    // leaked on purpose: elements are destroyed during static destruction, in no order we control
    std::vector<std::shared_ptr<UiElement>>& g_probes = *new std::vector<std::shared_ptr<UiElement>>();

    // ui_native_probe <image path> [raw] - test fixture: puts a native UiImage on the viewport. It is preloaded like a native tree
    // handed to an engine API, unless `raw` (what a developer who forgot the line gets: the tripwire reports it on its first draw).
    void CmdNativeProbe(const std::vector<std::string>& args)
    {
        if (args.empty()) { Logger::Log("usage: ui_native_probe <image path> [raw]"); return; }
        auto image = std::make_shared<UiImage>();
        image->ImagePath = args[0];
        image->size = glm::vec2(64.f, 64.f);
        if (args.size() < 2 || args[1] != "raw")
            UiPreload::Tree(*image);
        EngineMain::Viewport.AddChild(image);
        g_probes.push_back(image);
    }

    void CmdNativeProbeClear(const std::vector<std::string>&)
    {
        for (const std::shared_ptr<UiElement>& probe : g_probes)
            EngineMain::Viewport.RemoveChild(probe);
        g_probes.clear();
    }

    void CmdLazyReport(const std::vector<std::string>&)
    {
        Logger::Log("[UiPreload] %d lazy loads (%s)", UiPreload::LazyCount(), g_armed.load() ? "armed" : "not armed: no level has finished loading yet");
        for (int k = 0; k < kKinds; ++k)
            if (UiPreload::LazyCount(static_cast<UiPreload::Kind>(k)) > 0)
                Logger::Log("  %s: %d", UiPreload::KindName(static_cast<UiPreload::Kind>(k)), UiPreload::LazyCount(static_cast<UiPreload::Kind>(k)));
    }
}

const char* UiPreload::KindName(Kind kind)
{
    switch (kind)
    {
    case Kind::Document: return "document";
    case Kind::Image: return "image";
    case Kind::Font: return "font";
    case Kind::Sound: return "sound";
    case Kind::Model: return "model";
    case Kind::Video: return "video";
    case Kind::Texture: return "texture";
    default: return "?";
    }
}

UiPreload::Owner::Owner(const std::string& name) : m_previous(t_owner) { t_owner = name; }
UiPreload::Owner::~Owner() { t_owner = m_previous; }
UiPreload::Scope::Scope(bool inert) : m_inert(inert)
{
    ++t_depth;
    if (m_inert)
        ++t_inert;
}
UiPreload::Scope::~Scope()
{
    --t_depth;
    if (m_inert)
        --t_inert;
}
bool UiPreload::InScope() { return t_depth > 0; }
bool UiPreload::IsInert() { return t_inert > 0; }

void UiPreload::NoteLoad(Kind kind, const std::string& path)
{
    const bool legitimate = t_depth > 0 || AssetRegistry::IsLevelLoading() || !g_armed.load();
    if (legitimate && kind == Kind::Font)
        return;   // glyphs are generated by the thousand: only a lazy one is worth remembering
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (legitimate)
        {
            g_known.insert(path);
            return;
        }
        if (g_known.count(path) != 0 || !g_reported.insert(path).second)
            return;   // read during the load already, or reported already
    }

    ++g_lazy[static_cast<int>(kind)];
    ++g_lazyTotal;
    const std::string owner = t_owner.empty() ? std::string("none") : t_owner;
    if (Strict())
    {
        UiMarkupLog::Error(path, 0, 0, std::string("lazy ") + KindName(kind) + " load (owner: " + owner + "): nothing preloaded it during the level load");
        return;
    }
    if (g_logged.fetch_add(1) < kLoggedLazyLoads)
    {
        Logger::Warning("[UI-LAZY] %s %s (owner: %s)", KindName(kind), path.c_str(), owner.c_str());
        Logger::Warning("          nothing preloaded it during the level load: add UiPreload::Page(\"<the page that uses it>\") to the LoadAssets of what opens that page");
    }
}

void UiPreload::NoteTexture(const std::string& path)
{
    if (!AssetRegistry::IsTextureResident(path))
        NoteLoad(Kind::Texture, path);
}

void UiPreload::NoteVideo(const std::string& path)
{
    if (!AssetRegistry::IsVideoResident(path))
        NoteLoad(Kind::Video, path);
}

void UiPreload::NoteRequest(const std::string& path)
{
    if (path.empty() || t_depth > 0)
        return;   // inside a preload the closure already follows the page
    if (t_owner.empty() && !AssetRegistry::IsLevelLoading())
        return;   // a request while the game runs: the tripwire reports what it loads
    Page(path);
}

void UiPreload::NoteTree(const std::shared_ptr<UiElement>& root)
{
    if (!root || t_depth > 0)
        return;
    if (t_owner.empty() && !AssetRegistry::IsLevelLoading())
        return;   // handed over while the game runs: the tripwire reports what it loads
    if (!OnMainThread())
    {
        Enqueue([root]() { Tree(*root); });
        return;
    }
    Tree(*root);
}

void UiPreload::Page(const std::string& pathIn)
{
    if (pathIn.empty())
        return;
    const std::string path = UiActions::NormalizeLayoutPath(pathIn);
    if (!OnMainThread())
    {
        Enqueue([path]() { Page(path); });
        return;
    }
    RunPage(path);
}

void UiPreload::Images(const std::string& group, const std::vector<std::string>& paths)
{
    if (paths.empty() || Disabled())
        return;
    if (!OnMainThread())
    {
        Enqueue([group, paths]() { Images(group, paths); });
        return;
    }
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (!g_pagesDone.insert("images:" + group).second)
            return;
    }
    Scope scope;
    for (const std::string& path : paths)
        LoadImage(path);
    Logger::Log("[UiPreload] images %s: %d", group.c_str(), (int)paths.size());
}

UiPreload::PagePath& UiPreload::PagePath::operator=(const std::string& path)
{
    m_path = path;
    if (!path.empty())
        Page(path);
    return *this;
}

void UiPreload::NativeInstance(const char* className, std::function<std::shared_ptr<UiElement>()> make)
{
    const std::string key = std::string("native:") + className;
    if (!OnMainThread())
    {
        Enqueue([key, className, make]() { NativeInstance(className, make); });
        return;
    }
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (!g_pagesDone.insert(key).second)
            return;
    }
    Scope scope;
    const std::shared_ptr<UiElement> instance = make();
    if (instance)
        Tree(*instance);
}

void UiPreload::Tree(UiElement& root)
{
    if (Disabled())
        return;
    Scope scope;
    root.PreloadAssets();
    const std::vector<std::shared_ptr<UiElement>> children = root.children;
    for (const std::shared_ptr<UiElement>& child : children)
        if (child)
            Tree(*child);
}

void UiPreload::BeginEpoch()
{
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_known.clear();
        g_reported.clear();
        g_pagesDone.clear();
    }
    UiImageAtlas::ForgetStandalone();   // the textures the atlas held for big images are freed with the level; they are asked for again
}

void UiPreload::Arm() { g_armed = true; }

void UiPreload::ProcessQueue()
{
    if (!OnMainThread())
        return;
    std::vector<std::function<void()>> jobs;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        jobs.swap(g_queue);
    }
    for (auto& job : jobs)
        job();

    // A new language needs the glyphs of its strings.
    static uint32_t s_language = 0;
    const uint32_t version = Localisation::GetVersion();
    if (version != s_language)
    {
        s_language = version;
        WarmFonts();
    }
}

void UiPreload::WarmFonts()
{
    static std::map<int, uint32_t> s_warmed;   // face -> language version
    static uint32_t s_codepointsVersion = ~0u;
    static std::vector<uint32_t> s_codepoints;

    const uint32_t version = Localisation::GetVersion();
    const int faces = static_cast<int>(UiFontLibrary::FaceCount());
    bool needed = false;
    for (int face = 0; face < faces && !needed; ++face)
    {
        const auto it = s_warmed.find(face);
        needed = !UiFontLibrary::IsFallbackFace(face) && (it == s_warmed.end() || it->second != version);
    }
    if (!needed)
        return;

    Scope scope;
    if (s_codepointsVersion != version)
    {
        s_codepointsVersion = version;
        std::set<uint32_t> set;
        for (uint32_t cp = 32; cp < 127; ++cp)
            set.insert(cp);   // digits, letters and punctuation: text that is not in a string table (names, numbers)
        const std::string current = Localisation::GetCurrentLanguage();
        for (const std::string& language : { current, std::string("en") })
            for (const std::string& key : Localisation::KeysOf(language))
                for (uint32_t cp : UiDecodeUtf8(Localisation::GetString(key)))
                    if (cp >= 32)
                        set.insert(cp);
        s_codepoints.assign(set.begin(), set.end());
    }
    for (int face = 0; face < faces; ++face)
    {
        const auto it = s_warmed.find(face);
        if (UiFontLibrary::IsFallbackFace(face) || (it != s_warmed.end() && it->second == version))
            continue;
        for (uint32_t cp : s_codepoints)
            if (UiFontLibrary::HasCodepoint(face, cp))
                UiFontLibrary::Glyph(face, cp);
        s_warmed[face] = version;
    }
}

void UiPreload::Invalidate(const std::string&) { InvalidateAll(); }

void UiPreload::InvalidateAll()
{
    std::vector<std::string> again;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_leaves.clear();
        g_inertDone.clear();
        g_pagesDone.clear();
        again.assign(g_requested.begin(), g_requested.end());
    }
    for (const std::string& path : again)
        if (path.rfind("native:", 0) != 0)
            Enqueue([path]() { Page(path); });
}

int UiPreload::LazyCount() { return g_lazyTotal.load(); }
int UiPreload::LazyCount(Kind kind) { return g_lazy[static_cast<int>(kind)].load(); }

void UiPreload::ResetLazy()
{
    for (auto& counter : g_lazy)
        counter = 0;
    g_lazyTotal = 0;
    g_logged = 0;
    std::lock_guard<std::mutex> lock(g_mutex);
    g_reported.clear();   // the next lazy load of the same path is reported again (what was read during a load stays known)
}

bool UiPreload::Disabled()
{
    static const bool disabled = EngineMain::MainInstance != nullptr && EngineMain::MainInstance->Arguments.count("ui_no_preload") > 0;
    return disabled;
}

bool UiPreload::Strict()
{
    static const bool strict = EngineMain::MainInstance != nullptr && EngineMain::MainInstance->Arguments.count("ui_strict_preload") > 0;
    return strict;
}

void UiPreload::RegisterCommands()
{
    UiTestRunner::RegisterCommand("expect_lazy_loads", TestExpectLazy);
    UiTestRunner::RegisterCommand("reset_lazy_loads", TestResetLazy);
    UiTestRunner::RegisterCommand("expect_inert_match", TestExpectInertMatch);

    Console& console = Console::Get();
    console.RegisterCommand({ "ui_preload", "ui_preload <page> - preloads a markup page like UiPreload::Page", CmdPreload });
    console.RegisterCommand({ "ui_preload_dump", "ui_preload_dump <page> - logs every file the page leads to", CmdDump });
    console.RegisterCommand({ "ui_native_probe", "ui_native_probe <image> [raw] - test: a native UiImage on the viewport, preloaded unless raw", CmdNativeProbe });
    console.RegisterCommand({ "ui_native_probe_clear", "ui_native_probe_clear - removes the probes", CmdNativeProbeClear });
    console.RegisterCommand({ "ui_lazy_report", "ui_lazy_report - how many UI loads happened outside a preload (named [UI-LAZY] in the log)", CmdLazyReport });
}
