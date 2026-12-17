#include "ScriptHost.h"

#include <deque>
#include <cstdio>

#include <rscript.h>

#include "RsApi.h"
#include "../Entity.h"
#include "../Level.hpp"
#include "../Entities/Editor/LogicGraph.h"
#include "../Entities/Editor/Counter.h"
#include "../Logger.hpp"
#include "../Time.hpp"
#include "../RandomHelper.h"
#include "IncludeResolver.h"

// ---- free functions every script can call (they show up as nodes in the node editor) --------------------------------------------------------
namespace {
void Print(std::string text) { Logger::Log(text); }
void PrintWarning(std::string text) { Logger::Warning("%s", text.c_str()); }
void PrintError(std::string text) { Logger::Error("%s", text.c_str()); }
float GetGameTime() { return static_cast<float>(Time::GameTime); }
float GetDeltaTime() { return Time::DeltaTimeF; }
int32_t RandomInt(int32_t min, int32_t max) {
    if (max <= min) return min;
    const int64_t span = static_cast<int64_t>(max) - static_cast<int64_t>(min) + 1;
    return static_cast<int32_t>(min + RandomHelper::RandomInt() % span);
}
float RandomFloat(float min, float max) { return min + RandomHelper::RandomFloat() * (max - min); }
Entity* FindEntityByName(std::string name) { return Level::Current ? Level::Current->FindEntityWithName(name) : nullptr; }
}
RS_FUNCTION(Print, "text", "Writes a line to the game's log");
RS_FUNCTION(PrintWarning, "text", "Writes a warning to the game's log");
RS_FUNCTION(PrintError, "text", "Writes an error to the game's log");
RS_PURE_FUNCTION(GetGameTime, "", "Seconds since the level started");
RS_PURE_FUNCTION(GetDeltaTime, "", "Seconds the last frame took");
RS_FUNCTION(RandomInt, "min, max", "A random whole number from min to max (both included)");
RS_FUNCTION(RandomFloat, "min, max", "A random number from min up to max");
RS_PURE_FUNCTION(FindEntityByName, "name", "The entity with this name (targetname in the level), or null");

namespace rs {

namespace {

struct ScriptEntity { uint64_t raw; };
struct ScriptVec3 { float x, y, z; };   // trivially copyable, 8 bytes: the rscript handle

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
    // script slots -> invoker slots: a string argument becomes the address of a std::string, a vec3 is three consecutive float slots
    uint64_t a[24] = {};
    std::string strings[4];
    size_t nStr = 0, k = 0;
    for (const ParamInfo& p : b->method->params) {
        const rscript::Slot* s = args + first;
        if (p.type == "string" && nStr < 4) { strings[nStr] = std::string(call.Str(s[0])); a[k++] = reinterpret_cast<uint64_t>(&strings[nStr++]); }
        else if (p.type == "vec3") { for (int j = 0; j < 3 && k < 24; ++j) a[k++] = s[j].bits; }
        else if (k < 24) a[k++] = s[0].bits;
        first += p.type == "vec3" ? 3 : 1;
    }
    uint64_t r[4] = {};
    b->method->invoke(self, a, r);
    if (ret) {
        const std::string& t = b->method->ret;
        if (t == "vec3") { for (int j = 0; j < 3; ++j) ret[j] = rscript::Slot::FromU(r[j]); }
        else if (t == "string") ret[0] = call.MakeStr(*reinterpret_cast<const std::string*>(r[0]));
        else ret[0] = rscript::Slot::FromU(r[0]);
    }
    return true;
}

// FindEntityByLevelId<Class>("id"): the entity the level editor exported under that id, or null. `fn` carries nothing.
bool FindByIdThunk(void (*)(), rscript::NativeCall& call, const rscript::Slot* args, rscript::Slot* ret) {
    const std::string id(call.Str(args[0]));
    Entity* e = Level::Current ? Level::Current->FindEntityWithId(id) : nullptr;
    *ret = rscript::Slot::FromU(ScriptHost::HandleOf(e));
    return true;
}

// entity.As<Class>(): the same entity typed as `Class`, or null when it is not one. `fn` is the address of the class name (a std::string).
bool AsThunk(void (*fn)(), rscript::NativeCall&, const rscript::Slot* args, rscript::Slot* ret) {
    const std::string& target = *reinterpret_cast<const std::string*>(fn);
    bool ok = false;
    if (Entity* e = ScriptHost::Resolve(args[0].U())) {
        const auto& classes = Registry::Get().Classes();
        std::string cls = e->RsDynamicClassName();   // the most derived class that is a script class, then up through the script bases
        for (int guard = 0; guard < 32 && !cls.empty(); ++guard) {
            if (cls == target) { ok = true; break; }
            auto it = classes.find(cls);
            if (it == classes.end() || it->second.base == cls) break;
            cls = it->second.base;
        }
    }
    *ret = rscript::Slot::FromU(ok ? args[0].U() : 0ull);
    return true;
}

bool SelfThunk(void (*)(), rscript::NativeCall& call, const rscript::Slot*, rscript::Slot* ret) {
    *ret = rscript::Slot::FromU(ScriptHost::HandleOf(static_cast<Entity*>(call.owner)));
    return true;
}

// GraphTrace("<guid>"): counts one execution of a graph node for the owning entity (see ScriptHost::Trace).
bool TraceThunk(void (*)(), rscript::NativeCall& call, const rscript::Slot* args, rscript::Slot*) {
    ScriptHost::TraceData& t = ScriptHost::Trace(call.owner);
    ++t.counts[std::string(call.Str(args[0]))];
    t.dirty = true;
    return true;
}

// ---- event subscription ---------------------------------------------------------------------------------------------------------------
struct EventBinding { const EventInfo* ev; bool once; };

struct Subscription { rscript::Instance* inst; unsigned long long entity; const EventInfo* ev; int id; rscript::TaskId op; };
std::vector<Subscription>& Subscriptions() { static std::vector<Subscription> s; return s; }

rscript::ScriptValue PayloadValue(const std::string& type, uint64_t bits) {
    if (type == "bool") return rscript::ScriptValue::Bool(bits != 0);
    if (type == "float") return rscript::ScriptValue::Float(FromSlot<float>(bits));
    if (type == "double") return rscript::ScriptValue::Double(FromSlot<double>(bits));
    if (type.rfind("uint", 0) == 0) return rscript::ScriptValue::UInt(bits);
    return rscript::ScriptValue::Int(static_cast<int64_t>(bits));
}

// All payload values of an event firing: `v` is the slot array the event wrote (a vec3 takes three slots, a string is the address of a
// std::string that lives for the call, an entity is its script handle).
std::vector<rscript::ScriptValue> PayloadValues(const std::vector<std::string>& types, const uint64_t* v, size_t count) {
    std::vector<rscript::ScriptValue> out;
    const auto& classes = Registry::Get().Classes();
    for (size_t i = 0; i < types.size() && i < count; ++i) {
        const std::string& t = types[i];
        if (t == "vec3") {
            out.push_back(rscript::ScriptValue::Struct({rscript::ScriptValue::Float(FromSlot<float>(v[0])), rscript::ScriptValue::Float(FromSlot<float>(v[1])), rscript::ScriptValue::Float(FromSlot<float>(v[2]))}));
            v += 3;
        } else if (t == "string") {
            out.push_back(rscript::ScriptValue::String(*reinterpret_cast<const std::string*>(v[0])));
            v += 1;
        } else if (classes.count(t)) {
            out.push_back(rscript::ScriptValue::Handle(v[0]));
            v += 1;
        } else {
            out.push_back(PayloadValue(t, v[0]));
            v += 1;
        }
    }
    return out;
}

// `door.OnOpen.Subscribe(Handler)`: the handler runs whenever the event fires, with the source entity first when it declares it.
bool SubscribeThunk(void (*fn)(), rscript::NativeCall& call, const rscript::Slot* args, rscript::Slot*) {
    const EventBinding* b = reinterpret_cast<const EventBinding*>(fn);
    Entity* e = ScriptHost::Resolve(args[0].U());
    if (!e) { call.Fail("the entity no longer exists"); return false; }
    rscript::Instance* inst = call.instance;
    rscript::FunctionHandle h;
    h.index = static_cast<int32_t>(args[1].I());
    const rscript::FunctionInfo* fi = inst ? inst->GetFunction(h) : nullptr;
    if (!fi) { call.Fail("the event handler is not a script function"); return false; }
    const std::string id = inst->FunctionId(h);   // "Name(Entity<Door>,float)->void"
    const size_t open = id.find('(');
    // The source entity comes first when the handler declares it: a typed handle ("Entity<Door>"), or a plain "Entity" with room for it
    // (one more parameter than the payload has). A plain "Entity" that fills a payload slot is the payload: Trigger.OnEntered(Entity who).
    const bool entityFirst = open != std::string::npos && id.compare(open + 1, 6, "Entity") == 0;
    const bool typedFirst = entityFirst && id.size() > open + 7 && id[open + 7] == '<';
    const bool selfFirst = entityFirst && (typedFirst || fi->declParams.size() > b->ev->params.size());
    const bool coroutine = fi->IsCoroutine();
    const unsigned long long selfRaw = args[0].U();
    std::vector<std::string> types;
    for (const ParamInfo& p : b->ev->params) types.push_back(p.type);
    // a handler takes the source entity (optional) and then either the whole payload or nothing
    const size_t declared = fi->declParams.size();
    const size_t usePayload = declared > (selfFirst ? 1u : 0u) ? types.size() : 0u;
    auto handler = [inst, h, selfFirst, coroutine, selfRaw, types, usePayload](const uint64_t* v) {
        std::vector<rscript::ScriptValue> vals;
        if (selfFirst) vals.push_back(rscript::ScriptValue::Handle(selfRaw));
        if (usePayload) for (auto& x : PayloadValues(types, v, types.size())) vals.push_back(std::move(x));
        if (coroutine) {
            rscript::TaskId t = 0;
            inst->StartCoroutineValues(h, vals.data(), vals.size(), &t);
        } else {
            inst->InvokeValues(h, vals.data(), vals.size());
        }
    };
    const int sid = b->ev->subscribe(e, handler, b->once);
    Subscriptions().push_back({inst, selfRaw, b->ev, sid, 0});
    return true;
}

// `await door.OnOpen.Wait()`: completes the next time the event fires. Result: bool (no payload), Option<T> (one value) or Option<(A, B)>.
// A wait on an entity that is destroyed first stays pending until its task is cancelled (the host does not see the destruction yet).
rscript::NativeAsyncInfo MakeWaitInfo(const EventInfo* ev, uint32_t typeId) {
    rscript::NativeAsyncInfo info;
    info.operationTypeId = typeId;
    info.policy = rscript::AsyncSavePolicy::RejectSave;
    std::vector<std::string> types;
    for (const ParamInfo& p : ev->params) types.push_back(p.type);
    info.start = [ev, types](rscript::NativeAsyncCall& call) {
        Entity* e = call.args.empty() ? nullptr : ScriptHost::Resolve(call.args[0].u);
        if (!e) { call.Fail("the entity no longer exists"); return; }
        rscript::Instance* inst = call.instance;
        const rscript::TaskId op = call.op;
        const int sid = ev->subscribe(e, [inst, op, types](const uint64_t* v) {
            std::vector<rscript::ScriptValue> vals = PayloadValues(types, v, types.size());
            rscript::ScriptValue r;
            if (vals.empty()) r = rscript::ScriptValue::Bool(true);
            else if (vals.size() == 1) r = rscript::ScriptValue::Some(vals[0]);
            else r = rscript::ScriptValue::Some(rscript::ScriptValue::Tuple(vals));
            auto& subs = Subscriptions();
            for (size_t i = 0; i < subs.size(); ++i) if (subs[i].inst == inst && subs[i].op == op) { subs.erase(subs.begin() + static_cast<long>(i)); break; }
            inst->CompleteNativeOp(op, r);
        }, true);
        Subscriptions().push_back({inst, call.args[0].u, ev, sid, op});
    };
    info.cancel = [ev](rscript::NativeAsyncCall& call) {
        auto& subs = Subscriptions();
        for (size_t i = 0; i < subs.size(); ++i) {
            if (subs[i].inst != call.instance || subs[i].op != call.op) continue;
            if (Entity* e = ScriptHost::Resolve(subs[i].entity)) ev->cancel(e, subs[i].id);
            subs.erase(subs.begin() + static_cast<long>(i));
            break;
        }
    };
    return info;
}

} // namespace

void ScriptHost::ReleaseSubscriptions(rscript::Instance* inst) {
    auto& subs = Subscriptions();
    for (size_t i = 0; i < subs.size();) {
        if (subs[i].inst != inst) { ++i; continue; }
        if (Entity* e = Resolve(subs[i].entity)) subs[i].ev->cancel(e, subs[i].id);
        subs.erase(subs.begin() + static_cast<long>(i));
    }
}

uint64_t EntityToHandle(const Entity* e) { return ScriptHost::HandleOf(e); }
Entity* HandleToEntity(uint64_t handle) { return ScriptHost::Resolve(handle); }

unsigned long long ScriptHost::HandleOf(const Entity* e) {
    return e ? static_cast<unsigned long long>(static_cast<uint32_t>(e->Handle())) + 1ull : 0ull;   // +1: 0 is "no entity"
}

Entity* ScriptHost::Resolve(unsigned long long raw) {
    if (raw == 0) return nullptr;
    Entity* e = EcsWorld::GetEntity(static_cast<entt::entity>(static_cast<uint32_t>(raw - 1)));
    return e && !e->Destroyed ? e : nullptr;
}

ScriptHost::ScriptHost() : engine_(std::make_unique<rscript::Engine>()), includeResolver_(std::make_unique<RIncludeResolver>()) {
    rscript::Engine& en = *engine_;
    en.SetLogCallback([](rscript::LogSeverity severity, const std::string& message) {   // "no precompiled module" / "stale" warnings and compiler notes
        switch (severity) {
            case rscript::LogSeverity::Error: Logger::Error("%s", message.c_str()); break;
            case rscript::LogSeverity::Warning: Logger::Warning("%s", message.c_str()); break;
            default: Logger::Info("%s", message.c_str()); break;
        }
    });
    rscript::HandleTypeInfo root;   // lets a handle live across an await and into a save. Placeholder id: the ECS id; stable level ids come with the logic_graph entity.
    root.toStable = [](uint64_t raw, std::string& id) { id = std::to_string(raw); return true; };
    root.fromStable = [](const std::string& id, uint64_t& raw) { raw = std::strtoull(id.c_str(), nullptr, 10); return !id.empty(); };
    en.RegisterHandleFamily<ScriptEntity>("Entity", root);
    en.RegisterStruct<ScriptVec3>("vec3", {rscript::Field("x", &ScriptVec3::x), rscript::Field("y", &ScriptVec3::y), rscript::Field("z", &ScriptVec3::z)});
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
    static std::deque<EventBinding> eventBindings;
    for (const auto& kv : classes) {
        for (const EventInfo& ev : kv.second.events) {
            if (!ev.subscribe) continue;
            const std::string self = TypeFor(kv.first);
            std::string payload;
            for (const ParamInfo& p : ev.params) payload += (payload.empty() ? "" : ", ") + TypeFor(p.type);
            std::vector<std::string> sigs{"void()", "void(" + self + ")"};
            if (!payload.empty()) { sigs.push_back("void(" + payload + ")"); sigs.push_back("void(" + self + ", " + payload + ")"); }
            for (int once = 0; once < 2; ++once) {
                eventBindings.push_back({&ev, once != 0});
                rscript::NativeDecl decl;
                decl.Callback(1, sigs);
                decl.Doc(once ? "Runs the handler the next time the event fires" : "Runs the handler every time the event fires");
                en.RegisterRaw(self + "." + ev.name + (once ? ".SubscribeOnce" : ".Subscribe"), {self, "int32"}, "void", &SubscribeThunk,
                               reinterpret_cast<void (*)()>(&eventBindings.back()), rscript::NativeInfo(), decl, true);
            }
        }
    }
    uint32_t waitTypeId = 0x57414954;   // 'WAIT'
    for (const auto& kv : classes) {
        for (const EventInfo& ev : kv.second.events) {
            if (!ev.subscribe) continue;
            const std::string self = TypeFor(kv.first);
            std::string res = "bool";
            if (ev.params.size() == 1) res = "Option<" + TypeFor(ev.params[0].type) + ">";
            else if (ev.params.size() > 1) {
                res = "Option<(";
                for (size_t i = 0; i < ev.params.size(); ++i) res += (i ? ", " : "") + TypeFor(ev.params[i].type);
                res += ")>";
            }
            rscript::NativeDecl decl;
            decl.Doc("Waits until the event fires");
            en.RegisterAsyncMethod(self, ev.name + ".Wait", {self}, res, MakeWaitInfo(&ev, waitTypeId++), rscript::NativeInfo(), decl);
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
    for (const auto& kv : classes)
        en.RegisterRaw("FindEntityByLevelId<" + kv.first + ">", {"string"}, TypeFor(kv.first), &FindByIdThunk, nullptr, rscript::NativeInfo(),
                       rscript::NativeDecl().Params("id").Doc("The entity the level editor exported under this id (null when absent)"), false);
    static std::deque<std::string> castTargets;   // addresses must stay valid for the life of the program
    for (const auto& kv : classes) {
        if (kv.first == "Entity") continue;
        castTargets.push_back(kv.first);
        en.RegisterRaw("Entity.As<" + kv.first + ">", {"Entity"}, TypeFor(kv.first), &AsThunk, reinterpret_cast<void (*)()>(&castTargets.back()), rscript::NativeInfo::Pure(),
                       rscript::NativeDecl().Doc("The entity as a " + kv.first + ", or null when it is not one"), true);
    }
    en.RegisterRaw("Self", {}, "Entity", &SelfThunk, nullptr, rscript::NativeInfo(), rscript::NativeDecl().Doc("The entity that hosts this script"), false);
    en.RegisterRaw("GraphTrace", {"string"}, "void", &TraceThunk, nullptr, rscript::NativeInfo(), rscript::NativeDecl().Params("node").Doc("Counts one run of a node (the node editor adds these to published graph scripts)"), false);
}

ScriptHost::~ScriptHost() = default;

namespace {
std::map<const void*, ScriptHost::TraceData>& TraceTable() { static std::map<const void*, ScriptHost::TraceData> t; return t; }
}
ScriptHost::TraceData& ScriptHost::Trace(const void* owner) { return TraceTable()[owner]; }
void ScriptHost::ForgetTrace(const void* owner) { TraceTable().erase(owner); }

ScriptHost& ScriptHost::Shared() {
    static ScriptHost host;
    return host;
}

rscript::CompileOptions ScriptHost::Options() const {
    rscript::CompileOptions o;
    o.moduleId = "script";
    o.resolver = includeResolver_.get();
    return o;
}

std::shared_ptr<const rscript::Module> ScriptHost::Compile(const std::string& source, const std::string& sourceFilePath, std::string* errors) {
    const rscript::CompileOptions o = Options();
    rscript::SourceFile f;
    f.path = sourceFilePath;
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

namespace {
Event<void(float)> g_selfTestHit;
Event<void(glm::vec3, const std::string&)> g_selfTestMove;   // the event of the test-only class below
Event<void(Entity*)> g_selfTestEnter;                        // an entity payload, like Trigger.OnEntered(who)
struct SelfTestClass {   // registered for the duration of the self-test only: the real API (and its dump) never contains it
    SelfTestClass() {
        ClassInfo& c = Registry::Get().Class("SelfTestDoor");
        c.base = "Entity";
        EventInfo e;
        e.name = "OnHit";
        e.params.push_back({"force", "float", ""});
        e.subscribe = [](void*, std::function<void(const uint64_t*)> fn, bool once) {
            auto h = [fn](float f) { const uint64_t v[2] = {ToSlot<float>(f), 0}; fn(v); };
            return once ? g_selfTestHit.SubscribeOnce(h) : g_selfTestHit.Subscribe(h);
        };
        e.cancel = [](void*, int id) { return g_selfTestHit.Cancel(id); };
        c.events.push_back(std::move(e));
        EventInfo m;   // payload with a vec3 and a string
        m.name = "OnMove";
        m.params.push_back({"position", "vec3", ""});
        m.params.push_back({"label", "string", ""});
        m.subscribe = [](void*, std::function<void(const uint64_t*)> fn, bool once) {
            auto h = [fn](glm::vec3 p, const std::string& s) {
                uint64_t v[5] = {};
                uint64_t* w = v;
                Marshal<glm::vec3>::Write(w, p);
                Marshal<std::string>::Write(w, s);
                fn(v);
            };
            return once ? g_selfTestMove.SubscribeOnce(h) : g_selfTestMove.Subscribe(h);
        };
        m.cancel = [](void*, int id) { return g_selfTestMove.Cancel(id); };
        c.events.push_back(std::move(m));
        EventInfo n;   // payload with one entity
        n.name = "OnEnter";
        n.params.push_back({"who", "Entity", ""});
        n.subscribe = [](void*, std::function<void(const uint64_t*)> fn, bool once) {
            auto h = [fn](Entity* who) { const uint64_t v[2] = {ScriptHost::HandleOf(who), 0}; fn(v); };
            return once ? g_selfTestEnter.SubscribeOnce(h) : g_selfTestEnter.Subscribe(h);
        };
        n.cancel = [](void*, int id) { return g_selfTestEnter.Cancel(id); };
        c.events.push_back(std::move(n));
    }
    ~SelfTestClass() { Registry::Get().RemoveClass("SelfTestDoor"); }
};
}

std::string ScriptHost::SelfTest() {
    SelfTestClass testClass;
    ScriptHost host;
    std::string err;
    auto m = host.Compile("void Run() { Entity e = Self(); e.DestroyWithDelay(1.5); }", "scripts/selftest_destroy.rscript", &err);
    if (!m) return "compile failed: " + err;
    std::unique_ptr<Entity> e(new Entity());
    auto inst = host.Instantiate(m, e.get(), "selftest");
    if (!inst) return "could not create the instance";
    auto r = inst->Call("Run");
    if (!r.Ok()) return "the script faulted";
    if (e->destroyDelay.totalDuration != 1.5) return "DestroyWithDelay was not called on the entity (duration " + std::to_string(e->destroyDelay.totalDuration) + ")";

    // logic_graph entity: variables from keyvalues, OnStart, coroutine updates
    {
        LogicGraph lg;
        lg.variables["n"] = "41";
        if (!lg.Run("global int32 n = 0;\nvoid OnStart() { GraphTrace(\"nodeA\"); n += 1; GraphTrace(\"nodeA\"); }")) return "logic_graph: could not run the script";
        if (lg.instance->GetGlobal<int32_t>("n").Get() != 42) return "logic_graph: the variable keyvalue or OnStart did not apply";
        if (ScriptHost::Trace(&lg).counts["nodeA"] != 2) return "logic_graph: GraphTrace did not count";
        lg.Update();
    }

    if (LogicGraph::CompiledScriptOf("scripts/level/test_graph.rgraph.json") != "scripts/level/test_graph.g.rscript") return "logic_graph: wrong compiled script path";
    // files the editor reads: <script>.trace.json and <script>.faults.json land through the engine's file system
    {
        LogicGraph lg;
        lg.scriptPath = "scripts/selftest_logic.g.rscript";
        lg.variables["z"] = "0";
        if (!lg.Run("global int32 z = 0;\nvoid OnStart()\n{\n    GraphTrace(\"nodeT\");   // nodeT\n    int32 q = 5 / z;   // nodeF\n}")) return "logic_graph files: could not run";
        lg.FlushTrace(true);
        const std::string trace = FileSystemEngine::ReadFile("scripts/selftest_logic.g.rscript.trace.json");
        if (trace.find("\"nodeT\":1") == std::string::npos) return "trace file missing or wrong: '" + trace + "'";
        const std::string faults = FileSystemEngine::ReadFile("scripts/selftest_logic.g.rscript.faults.json");
        if (faults.find("\"node\":\"nodeF\"") == std::string::npos) return "faults file missing or wrong: '" + faults + "'";
    }

    {   // level actions from a script
        auto fa = host.Compile("void F() { Entity e = Self(); e.Fire(\"noop\"); e.FireTargets(\"nobody\", \"noop\"); }", "scripts/selftest_fire.rscript", &err);
        if (!fa) return "Fire script: compile failed: " + err;
        auto instFa = host.Instantiate(fa, e.get(), "selftest-fire");
        if (!instFa || !instFa->Call("F").Ok()) return "Fire script faulted";
    }
    // vec3 argument
    auto mv = host.Compile("void Move() { Entity e = Self(); e.Teleport(vec3(1.0, 2.0, 3.0)); }", "scripts/selftest_vec3.rscript", &err);
    if (!mv) return "vec3 script: compile failed: " + err;
    auto instMv = host.Instantiate(mv, e.get(), "selftest-vec3");
    if (!instMv || !instMv->Call("Move").Ok()) return "vec3 script faulted";
    if (e->Position.x != 1.0f || e->Position.y != 2.0f || e->Position.z != 3.0f) return "Teleport did not receive the vec3";
    {   // vec3 and string results
        e->Name = "gate";
        auto rv = host.Compile("global float py = 0.0; global int32 nlen = 0; void Read() { Entity s = Self(); vec3 p = s.GetPosition(); py = p.y; nlen = int32(s.GetName().Length); }", "scripts/selftest_results.rscript", &err);
        if (!rv) return "result script: compile failed: " + err;
        auto instRv = host.Instantiate(rv, e.get(), "selftest-results");
        if (!instRv || !instRv->Call("Read").Ok()) return "result script faulted";
        if (instRv->GetGlobal<float>("py").Get() != 2.0f || instRv->GetGlobal<int32_t>("nlen").Get() != 4) return "vec3 / string results did not arrive";
    }

    // events: a handler subscribed from a script runs when C++ fires the event
    auto m2 = host.Compile(
        "global float got = 0.0; global int32 calls = 0;\n"
        "void OnHit(Entity<SelfTestDoor> d, float f) { got = f; calls += 1; }\n"
        "void OnceHit() { calls += 100; }\n"
        "void Setup(Entity<SelfTestDoor> d) { d.OnHit.Subscribe(OnHit); d.OnHit.SubscribeOnce(OnceHit); }", "scripts/selftest_events.rscript", &err);
    if (!m2) return "event script: compile failed: " + err;
    auto inst2 = host.Instantiate(m2, e.get(), "selftest-events");
    if (!inst2) return "could not create the event instance";
    if (!inst2->Call("Setup", rscript::ScriptValue::Handle(HandleOf(e.get()))).Ok()) return "event script: Setup faulted";
    g_selfTestHit(4.5f);
    g_selfTestHit(1.0f);
    const int calls = inst2->GetGlobal<int32_t>("calls").Get();
    const float got = inst2->GetGlobal<float>("got").Get();
    if (calls != 102 || got != 1.0f) return "event handlers: calls " + std::to_string(calls) + " (want 102), last value " + std::to_string(got) + " (want 1)";
    ReleaseSubscriptions(inst2.get());
    g_selfTestHit(9.0f);
    if (inst2->GetGlobal<int32_t>("calls").Get() != 102) return "a released subscription still fired";
    // vec3 and string payloads
    auto m4 = host.Compile(
        "global float mx = 0.0; global int32 slen = 0;\n"
        "void OnMove(vec3 p, string s) { mx = p.x; slen = int32(s.Length); }\n"
        "void Setup(Entity<SelfTestDoor> d) { d.OnMove.Subscribe(OnMove); }", "scripts/selftest_payload.rscript", &err);
    if (!m4) return "payload script: compile failed: " + err;
    auto inst4 = host.Instantiate(m4, e.get(), "selftest-payload");
    if (!inst4 || !inst4->Call("Setup", rscript::ScriptValue::Handle(HandleOf(e.get()))).Ok()) return "payload script: Setup failed";
    g_selfTestMove(glm::vec3(3.5f, 0, 0), "hello");
    if (inst4->GetGlobal<float>("mx").Get() != 3.5f || inst4->GetGlobal<int32_t>("slen").Get() != 5) return "vec3 / string event payload did not arrive";
    ReleaseSubscriptions(inst4.get());
    {   // an entity payload that a plain `Entity` handler takes as its own parameter (the node editor's "On Entered" does): it is who entered, not the source
        std::unique_ptr<Entity> who(new Entity());
        auto m5 = host.Compile(
            "void OnEnter(Entity who) { who.Teleport(vec3(7.0, 8.0, 9.0)); }\n"
            "void Setup(Entity<SelfTestDoor> d) { d.OnEnter.Subscribe(OnEnter); }", "scripts/selftest_entity_payload.rscript", &err);
        if (!m5) return "entity payload script: compile failed: " + err;
        auto inst5 = host.Instantiate(m5, e.get(), "selftest-entity-payload");
        if (!inst5 || !inst5->Call("Setup", rscript::ScriptValue::Handle(HandleOf(e.get()))).Ok()) return "entity payload script: Setup failed";
        g_selfTestEnter(who.get());
        if (who->Position.x != 7.0f || who->Position.y != 8.0f) return "an event's entity payload did not reach the handler";
        if (e->Position.x != 1.0f) return "a plain Entity handler parameter received the source entity instead of the payload";
        ReleaseSubscriptions(inst5.get());
    }
    {   // entity.As<Class>(): the entity typed as its class, null for any other
        std::unique_ptr<Counter> counter(new Counter());
        auto m6 = host.Compile(
            "global int32 asCounter = -1; global int32 asDoor = -1; global int32 asSelf = -1;\n"
            "void Check(Entity e) { asCounter = e.As<Counter>() != null ? 1 : 0; asDoor = e.As<Door>() != null ? 1 : 0; Entity<Counter> c = e.As<Counter>(); asSelf = c == e ? 1 : 0; }", "scripts/selftest_cast.rscript", &err);
        if (!m6) return "cast script: compile failed: " + err;
        auto inst6 = host.Instantiate(m6, e.get(), "selftest-cast");
        if (!inst6 || !inst6->Call("Check", rscript::ScriptValue::Handle(HandleOf(counter.get()))).Ok()) return "cast script faulted";
        if (inst6->GetGlobal<int32_t>("asCounter").Get() != 1 || inst6->GetGlobal<int32_t>("asDoor").Get() != 0) return "As<Class> did not tell a Counter from a Door";
        if (inst6->GetGlobal<int32_t>("asSelf").Get() != 1) return "As<Class> did not keep the entity";
        if (!inst6->Call("Check", rscript::ScriptValue::Handle(HandleOf(e.get()))).Ok()) return "cast script faulted on a plain entity";
        if (inst6->GetGlobal<int32_t>("asCounter").Get() != 0) return "As<Counter> accepted a plain entity";
    }
    // Wait
    auto m3 = host.Compile(
        "global float waited = 0.0; global int32 done = 0;\n"
        "coroutine void W(Entity<SelfTestDoor> d) { Option<float> r = await d.OnHit.Wait(); done += 1; waited = match (r) { None => -1.0, Some(x) => x }; }", "scripts/selftest_wait.rscript", &err);
    if (!m3) return "wait script: compile failed: " + err;
    auto inst3 = host.Instantiate(m3, e.get(), "selftest-wait");
    if (!inst3) return "could not create the wait instance";
    rscript::TaskId wt = 0;
    if (!inst3->StartCoroutine(&wt, inst3->Find("W"), rscript::ScriptValue::Handle(HandleOf(e.get()))).Ok()) return "wait script: could not start";
    inst3->UpdateCoroutines(0.016);
    if (inst3->GetGlobal<int32_t>("done").Get() != 0) return "Wait completed before the event";
    g_selfTestHit(6.5f);
    inst3->UpdateCoroutines(0.016);
    if (inst3->GetGlobal<int32_t>("done").Get() != 1 || inst3->GetGlobal<float>("waited").Get() != 6.5f) return "Wait did not deliver the payload";
    g_selfTestHit(7.5f);
    inst3->UpdateCoroutines(0.016);
    if (inst3->GetGlobal<int32_t>("done").Get() != 1) return "Wait fired twice";
    return std::string();
}

} // namespace rs
