#include "ScriptHost.h"

#ifdef ENGINE_HAS_RSCRIPT

#include <deque>

#include <rscript.h>

#include "RsApi.h"
#include "../Entity.h"

namespace rs {

namespace {

struct ScriptEntity { uint64_t raw; };   // trivially copyable, 8 bytes: the rscript handle

std::string TypeFor(const std::string& t) {   // registry type name -> script type name (classes become handle types)
    const auto& classes = Registry::Get().Classes();
    if (classes.count(t)) return t == "Entity" ? "Entity" : "Entity<" + t + ">";
    return t;
}

// One thunk for every registered native: `fn` carries the MethodInfo.
struct Binding { const MethodInfo* method; bool isMethod; };

bool Thunk(void (*fn)(), rscript::NativeCall& call, const rscript::Slot* args, rscript::Slot* ret) {
    const Binding* b = reinterpret_cast<const Binding*>(fn);
    void* self = nullptr;
    size_t first = 0;
    if (b->isMethod) {
        Entity* e = ScriptHost::Resolve(args[0].U());
        if (!e) { call.Fail("the entity no longer exists"); return false; }
        self = e;
        first = 1;
    }
    uint64_t a[16] = {};
    const size_t n = b->method->params.size();
    for (size_t i = 0; i < n && i < 16; ++i) a[i] = args[first + i].bits;
    uint64_t r = 0;
    b->method->invoke(self, a, &r);
    if (ret) *ret = rscript::Slot::FromU(r);
    return true;
}

bool SelfThunk(void (*)(), rscript::NativeCall& call, const rscript::Slot*, rscript::Slot* ret) {
    *ret = rscript::Slot::FromU(ScriptHost::HandleOf(static_cast<Entity*>(call.owner)));
    return true;
}

} // namespace

unsigned long long ScriptHost::HandleOf(const Entity* e) {
    return e ? static_cast<unsigned long long>(static_cast<uint32_t>(e->Handle())) + 1ull : 0ull;   // +1: 0 is "no entity"
}

Entity* ScriptHost::Resolve(unsigned long long raw) {
    if (raw == 0) return nullptr;
    Entity* e = EcsWorld::GetEntity(static_cast<entt::entity>(static_cast<uint32_t>(raw - 1)));
    return e && !e->Destroyed ? e : nullptr;
}

ScriptHost::ScriptHost() : engine_(std::make_unique<rscript::Engine>()) {
    rscript::Engine& en = *engine_;
    en.RegisterHandleFamily<ScriptEntity>("Entity");
    const auto& classes = Registry::Get().Classes();
    for (const auto& kv : classes) {   // Entity<Door> converts to its base; the family root is Entity
        if (kv.first == "Entity") continue;
        const std::string base = kv.second.base == "Entity" || kv.second.base.empty() || !classes.count(kv.second.base) ? std::string() : kv.second.base;
        en.RegisterFamilyMember<ScriptEntity>("Entity", kv.first, base);
    }
    static std::deque<Binding> bindings;   // addresses must stay valid for the life of the program
    for (const auto& kv : classes) {
        for (const MethodInfo& m : kv.second.methods) {
            if (!m.invoke) continue;
            bindings.push_back({&m, true});
            std::vector<std::string> types{TypeFor(kv.first)};
            std::string names;
            for (const ParamInfo& p : m.params) {
                types.push_back(TypeFor(p.type));
                names += (names.empty() ? "" : ", ") + p.name + (p.defaultText.empty() ? "" : " = " + p.defaultText);
            }
            rscript::NativeDecl decl;
            if (!names.empty()) decl.Params(names);
            if (!m.doc.empty()) decl.Doc(m.doc);
            en.RegisterRaw(TypeFor(kv.first) + "." + m.name, types, TypeFor(m.ret), &Thunk, reinterpret_cast<void (*)()>(&bindings.back()),
                           m.pure ? rscript::NativeInfo::Pure() : rscript::NativeInfo(), decl, true);
        }
    }
    for (const MethodInfo& m : Registry::Get().Functions()) {
        if (!m.invoke) continue;
        bindings.push_back({&m, false});
        std::vector<std::string> types;
        std::string names;
        for (const ParamInfo& p : m.params) {
            types.push_back(TypeFor(p.type));
            names += (names.empty() ? "" : ", ") + p.name + (p.defaultText.empty() ? "" : " = " + p.defaultText);
        }
        rscript::NativeDecl decl;
        if (!names.empty()) decl.Params(names);
        if (!m.doc.empty()) decl.Doc(m.doc);
        en.RegisterRaw(m.name, types, TypeFor(m.ret), &Thunk, reinterpret_cast<void (*)()>(&bindings.back()),
                       m.pure ? rscript::NativeInfo::Pure() : rscript::NativeInfo(), decl, false);
    }
    en.RegisterRaw("Self", {}, "Entity", &SelfThunk, nullptr, rscript::NativeInfo(), rscript::NativeDecl().Doc("The entity that hosts this script"), false);
}

ScriptHost::~ScriptHost() = default;

std::shared_ptr<const rscript::Module> ScriptHost::Compile(const std::string& source, std::string* errors) {
    rscript::CompileOptions o;
    o.moduleId = "script";
    rscript::SourceFile f;
    f.path = "main.rscript";
    f.text = source;
    rscript::CompileResult r = engine_->Compile(f, o);
    if (!r.ok) { if (errors) *errors = r.FormatDiagnostics(); return nullptr; }
    return r.module;
}

std::unique_ptr<rscript::Instance> ScriptHost::Instantiate(std::shared_ptr<const rscript::Module> module, Entity* owner, const std::string& instanceId) {
    rscript::InstanceDesc d;
    d.instanceId = instanceId;
    d.ownerContext = owner;
    std::vector<std::string> errs;
    return engine_->CreateInstance(std::move(module), d, &errs);
}

std::string ScriptHost::SelfTest() {
    ScriptHost host;
    std::string err;
    auto m = host.Compile("void Run() { Entity e = Self(); e.DestroyWithDelay(1.5); }", &err);
    if (!m) return "compile failed: " + err;
    std::unique_ptr<Entity> e(new Entity());
    auto inst = host.Instantiate(m, e.get(), "selftest");
    if (!inst) return "could not create the instance";
    auto r = inst->Call("Run");
    if (!r.Ok()) return "the script faulted";
    if (e->destroyDelay.totalDuration != 1.5) return "DestroyWithDelay was not called on the entity (duration " + std::to_string(e->destroyDelay.totalDuration) + ")";
    return std::string();
}

} // namespace rs

#endif
