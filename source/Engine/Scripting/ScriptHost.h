// ScriptHost - rscript inside the engine (visual scripting step 2). Binds rs::Registry (RsApi.h) to an rscript::Engine: the script handle,
// one native per registered method, compile and instantiate. rscript is compiled into the engine from the vendored copy (includedLibraries/rscript_include_all.cpp).
// No rscript type appears in Entity.h; only this file and ScriptHost.cpp include rscript.h.
#pragma once


#include <map>
#include <memory>
#include <string>
#include <vector>

namespace rscript { class Engine; class Instance; struct Module; struct CompileOptions; }
class Entity;
class RIncludeResolver;
namespace rs {

class ScriptHost {
public:
    ScriptHost();
    ~ScriptHost();

    // The one set of compile options every script of the game is compiled with (also by the Native AOT bake, see ScriptBake.h).
    rscript::CompileOptions Options() const;
    // Compiles source text; on failure returns null and fills `errors`.
    std::shared_ptr<const rscript::Module> Compile(const std::string& source, const std::string& sourceFilePath, std::string* errors);
    // `owner` is what `Self()` returns inside the script (the logic_graph entity later).
    std::unique_ptr<rscript::Instance> Instantiate(std::shared_ptr<const rscript::Module> module, Entity* owner, const std::string& instanceId);

    // The host the level's logic_graph entities share (created on first use, after every class registered).
    static ScriptHost& Shared();

    rscript::Engine& Engine() { return *engine_; }

    // The script handle of an entity: its ECS id. Resolve returns null for a stale handle or an entity that is being destroyed.
    static unsigned long long HandleOf(const Entity* e);
    static Entity* Resolve(unsigned long long raw);
    // Cancels every event subscription the instance made (call before destroying it; the handlers point into it).
    static void ReleaseSubscriptions(rscript::Instance* inst);

    // Execution trace of generated graph scripts: the script calls GraphTrace("<node guid>") before each node; the counts are kept per
    // owning entity. Dirty is set by every hit and cleared by TakeTrace (the owner writes the file when something changed).
    struct TraceData { std::map<std::string, unsigned long long> counts; bool dirty = false; };
    static TraceData& Trace(const void* owner);
    static void ForgetTrace(const void* owner);

    // Self-test used by `--script-selftest`: a script calls registered methods on a real Entity. Returns an empty string when it passed.
    static std::string SelfTest();

private:
    std::unique_ptr<rscript::Engine> engine_;
    std::unique_ptr<RIncludeResolver> includeResolver_;
};

} // namespace rs
