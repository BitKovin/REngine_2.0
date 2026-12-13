// RsApi.h - engine API registration for visual scripting (docs: rscript/docs/VISUAL_SCRIPTING_DESIGN.md section 3).
//
// Header only, no dependency on rscript or on the rest of the engine. Programmers annotate classes, events and free functions next to their
// declaration; nothing is added to a central list. Registration runs during static initialization and fills rs::Registry, which can write the
// API file the node editor loads (Registry::DumpApiJson, format of rgraph::Library::LoadFunctionsJson).
//
//   class Door : public Entity {
//       RS_CLASS(Door, Entity);
//   public:
//       RS_EVENT0(OnOpened);
//       RS_EVENT(OnBlocked, Entity* blocker, float force);
//       void Open(float speed = 1.0f);
//       RS_METHOD(Open, "speed = 1.0", "Opens the door");
//       bool IsOpen() const;
//       RS_PURE_METHOD(IsOpen, "", "True while open");
//   };
//
// Linker note: registrars of a static library are dropped when nothing references their object file. Link the engine whole-archive (or as an
// OBJECT library) for the script API to see engine classes; game code compiled into the executable always works.
#pragma once

#include <cctype>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <tuple>
#include <string>
#include <type_traits>
#include <typeinfo>
#include <utility>
#include <vector>

namespace rs {

// ---- type names ---------------------------------------------------------------------------------------------------------------------
// Script names of C++ types. Entity pointers and references become the script handle type of the class (`Door*` -> `Door`).
template <class T> struct TypeName;
template <> struct TypeName<void> { static std::string Get() { return "void"; } };
template <> struct TypeName<bool> { static std::string Get() { return "bool"; } };
template <> struct TypeName<int8_t> { static std::string Get() { return "int8"; } };
template <> struct TypeName<int16_t> { static std::string Get() { return "int16"; } };
template <> struct TypeName<int32_t> { static std::string Get() { return "int32"; } };
template <> struct TypeName<int64_t> { static std::string Get() { return "int64"; } };
template <> struct TypeName<uint8_t> { static std::string Get() { return "uint8"; } };
template <> struct TypeName<uint16_t> { static std::string Get() { return "uint16"; } };
template <> struct TypeName<uint32_t> { static std::string Get() { return "uint32"; } };
template <> struct TypeName<uint64_t> { static std::string Get() { return "uint64"; } };
template <> struct TypeName<float> { static std::string Get() { return "float"; } };
template <> struct TypeName<double> { static std::string Get() { return "double"; } };
template <> struct TypeName<std::string> { static std::string Get() { return "string"; } };
template <> struct TypeName<const char*> { static std::string Get() { return "string"; } };
// classes that declare RS_CLASS name themselves: `static const char* RsClassName()`
template <class T, class = void> struct HasClassName : std::false_type {};
template <class T> struct HasClassName<T, std::void_t<decltype(T::RsClassName())>> : std::true_type {};
template <class T> struct TypeName<T*> {
    static std::string Get() { if constexpr (HasClassName<T>::value) return T::RsClassName(); else return TypeName<std::remove_cv_t<T>>::Get(); }
};
template <class T> struct TypeName<T&> { static std::string Get() { return TypeName<std::remove_cv_t<T>>::Get(); } };
template <class T> struct TypeName<const T> { static std::string Get() { return TypeName<T>::Get(); } };
template <class T> struct TypeName<const T&> { static std::string Get() { return TypeName<std::remove_cv_t<T>>::Get(); } };

// ---- description --------------------------------------------------------------------------------------------------------------------
struct ParamInfo { std::string name, type, defaultText; };

// Run-time call of a registered method on raw 64-bit slots (the layout rscript uses: integers sign-extended, float in the low 32 bits,
// bool 0/1, handles as their raw id). `self` is the receiver object (null for a free function). Only for signatures made of such types.
using Invoker = std::function<void(void* self, const uint64_t* args, uint64_t* ret)>;

struct MethodInfo {
    std::string name;              // "Open" (a class member) or "GetPlayer" (a free function)
    Invoker invoke;                // empty when a parameter or the result is not a plain slot value (strings, vectors ...)
    std::string ret = "void";
    std::vector<ParamInfo> params; // without the receiver
    bool pure = false;             // no side effects: the editor offers a data node
    bool latent = false;           // await it
    std::string category, doc;
};

// Erased access to an event of a live object, for the script host. Present only when every payload value is a plain slot value.
// subscribe(self, handler, once) returns an id; the handler receives the payload as raw slot values. cancel(self, id) removes it.
struct EventInfo {
    std::string name;
    std::vector<ParamInfo> params;
    std::string doc;
    std::function<int(void* self, std::function<void(const uint64_t*)> handler, bool once)> subscribe;
    std::function<bool(void* self, int id)> cancel;
};

struct ClassInfo {
    std::string name, base, doc, category;
    std::vector<MethodInfo> methods;
    std::vector<EventInfo> events;
};

// "speed = 1.0, other" -> names and defaults, in order. Commas inside quotes or brackets do not split.
inline std::vector<std::pair<std::string, std::string>> ParseParamText(const std::string& text) {
    std::vector<std::pair<std::string, std::string>> r;
    std::string cur;
    int depth = 0;
    bool quote = false;
    auto flush = [&] {
        size_t a = cur.find_first_not_of(" \t\r\n");
        if (a != std::string::npos) {
            size_t b = cur.find_last_not_of(" \t\r\n");
            std::string t = cur.substr(a, b - a + 1);
            size_t eq = t.find('=');
            std::string name = t.substr(0, eq), def;
            if (eq != std::string::npos) def = t.substr(eq + 1);
            auto trim = [](std::string s) {
                size_t x = s.find_first_not_of(" \t"), y = s.find_last_not_of(" \t");
                return x == std::string::npos ? std::string() : s.substr(x, y - x + 1);
            };
            name = trim(name);
            // a C++ parameter text ("Entity* blocker") keeps only its last identifier
            size_t k = name.find_last_of(" \t*&");
            if (k != std::string::npos) name = name.substr(k + 1);
            r.emplace_back(name, trim(def));
        }
        cur.clear();
    };
    for (char c : text) {
        if (c == '"') quote = !quote;
        if (!quote && (c == '(' || c == '[' || c == '<' || c == '{')) ++depth;
        if (!quote && (c == ')' || c == ']' || c == '>' || c == '}')) --depth;
        if (c == ',' && depth == 0 && !quote) flush(); else cur += c;
    }
    flush();
    return r;
}

// ---- function type traits -----------------------------------------------------------------------------------------------------------
template <class F> struct FnTraits;
template <class R, class... A> struct FnTraits<R (*)(A...)> {
    using Ret = R;
    static std::vector<std::string> Types() { return {TypeName<A>::Get()...}; }
};
template <class R, class... A> struct FnTraits<R(A...)> : FnTraits<R (*)(A...)> {};
template <class R, class C, class... A> struct FnTraits<R (C::*)(A...)> : FnTraits<R (*)(A...)> {};
template <class R, class C, class... A> struct FnTraits<R (C::*)(A...) const> : FnTraits<R (*)(A...)> {};

// ---- slot values ----------------------------------------------------------------------------------------------------------------------
template <class T> constexpr bool IsSlotValue = std::is_arithmetic_v<T>;

template <class T> T FromSlot(uint64_t bits) {
    if constexpr (std::is_same_v<T, bool>) return bits != 0;
    else if constexpr (std::is_same_v<T, float>) { uint32_t t = static_cast<uint32_t>(bits); float v; std::memcpy(&v, &t, 4); return v; }
    else if constexpr (std::is_same_v<T, double>) { double v; std::memcpy(&v, &bits, 8); return v; }
    else return static_cast<T>(static_cast<int64_t>(bits));
}
template <class T> uint64_t ToSlot(T v) {
    if constexpr (std::is_same_v<T, bool>) return v ? 1u : 0u;
    else if constexpr (std::is_same_v<T, float>) { uint32_t t; std::memcpy(&t, &v, 4); return t; }
    else if constexpr (std::is_same_v<T, double>) { uint64_t t; std::memcpy(&t, &v, 8); return t; }
    else return static_cast<uint64_t>(static_cast<int64_t>(v));
}

// How a parameter type travels through the raw slot array of an Invoker. Specialize Marshal for engine value types (see RsEngineTypes.h).
// Read advances the cursor by Slots; a string parameter arrives as the address of a std::string owned by the caller of the invoker.
template <class T, class = void> struct Marshal { static constexpr bool ok = false; };
template <class T> struct Marshal<T, std::enable_if_t<std::is_arithmetic_v<T>>> {
    static constexpr bool ok = true;
    static constexpr int Slots = 1;
    static T Read(const uint64_t*& p) { return FromSlot<T>(*p++); }
    static void Write(uint64_t*& p, const T& v) { *p++ = ToSlot<T>(v); }
};
template <> struct Marshal<std::string> {
    static constexpr bool ok = true;
    static constexpr int Slots = 1;
    static std::string Read(const uint64_t*& p) { return *reinterpret_cast<const std::string*>(*p++); }
    static void Write(uint64_t*& p, const std::string& v) { *p++ = reinterpret_cast<uint64_t>(&v); }   // valid only for the duration of the call
};

template <class... A, class F> decltype(auto) WithArgs(const uint64_t* a, F&& f) {
    const uint64_t* p = a;
    std::tuple<std::decay_t<A>...> t{Marshal<std::decay_t<A>>::Read(p)...};   // braced: read left to right
    return std::apply(f, std::move(t));
}

// Writes a call's result into the result slots (up to four: a vec3 takes three). A string result stays valid until the next call on this thread.
template <class T> void WriteResult(uint64_t*& w, const T& v) {
    if constexpr (std::is_same_v<std::decay_t<T>, std::string>) {
        static thread_local std::string keep;
        keep = v;
        *w++ = reinterpret_cast<uint64_t>(&keep);
    } else {
        Marshal<std::decay_t<T>>::Write(w, v);
    }
}

template <class C, class R, class... A>
Invoker MakeInvoker(R (C::*pmf)(A...)) {
    if constexpr ((Marshal<std::decay_t<A>>::ok && ...) && (Marshal<std::decay_t<R>>::ok || std::is_void_v<R>))
        return [pmf](void* self, const uint64_t* a, uint64_t* r) {
            C* obj = static_cast<C*>(self);
            auto call = [&](auto&&... v) -> R { return (obj->*pmf)(std::forward<decltype(v)>(v)...); };
            if constexpr (std::is_void_v<R>) WithArgs<A...>(a, call);
            else if (r) { uint64_t* w = r; WriteResult<std::decay_t<R>>(w, WithArgs<A...>(a, call)); }
            else WithArgs<A...>(a, call);
        };
    else return Invoker();
}
template <class C, class R, class... A>
Invoker MakeInvoker(R (C::*pmf)(A...) const) {
    return MakeInvoker<C, R, A...>(reinterpret_cast<R (C::*)(A...)>(pmf));   // a const member is called through a non-const pointer: same layout
}
template <class R, class... A>
Invoker MakeInvoker(R (*fn)(A...)) {
    if constexpr ((Marshal<std::decay_t<A>>::ok && ...) && (Marshal<std::decay_t<R>>::ok || std::is_void_v<R>))
        return [fn](void*, const uint64_t* a, uint64_t* r) {
            auto call = [&](auto&&... v) -> R { return fn(std::forward<decltype(v)>(v)...); };
            if constexpr (std::is_void_v<R>) WithArgs<A...>(a, call);
            else if (r) { uint64_t* w = r; WriteResult<std::decay_t<R>>(w, WithArgs<A...>(a, call)); }
            else WithArgs<A...>(a, call);
        };
    else return Invoker();
}

// ---- registry -----------------------------------------------------------------------------------------------------------------------
class Registry {
public:
    static Registry& Get() { static Registry r; return r; }

    ClassInfo& Class(const std::string& name) { ClassInfo& c = classes_[name]; c.name = name; return c; }
    const std::map<std::string, ClassInfo>& Classes() const { return classes_; }
    void RemoveClass(const std::string& name) { classes_.erase(name); }
    const std::vector<MethodInfo>& Functions() const { return functions_; }
    void AddFunction(MethodInfo f) { for (auto& x : functions_) if (x.name == f.name) { x = std::move(f); return; } functions_.push_back(std::move(f)); }

    // The file the node editor loads ("Load API..."): {"functions":[...], "events":[...]} as read by rgraph::Library::LoadFunctionsJson.
    // Class members are "Class.Name" with the receiver `self` first; events become entries of "events" (payload = their parameters).
    std::string DumpApiJson() const {
        std::string fs, es;
        auto params = [](const std::vector<ParamInfo>& ps, const std::string& selfType) {
            std::string s = "[";
            bool first = true;
            if (!selfType.empty()) { s += "{\"name\":\"self\",\"type\":" + Q(selfType) + "}"; first = false; }
            for (const ParamInfo& p : ps) {
                s += std::string(first ? "" : ",") + "{\"name\":" + Q(p.name) + ",\"type\":" + Q(p.type);
                if (!p.defaultText.empty()) s += ",\"default\":" + Q(p.defaultText);
                s += "}";
                first = false;
            }
            return s + "]";
        };
        auto fn = [&](const MethodInfo& m, const std::string& cls) {
            std::string s = "{\"name\":" + Q(cls.empty() ? m.name : cls + "." + m.name) + ",\"ret\":" + Q(m.ret);
            if (!cls.empty()) s += ",\"method\":true";
            if (m.pure) s += ",\"pure\":true";
            if (m.latent) s += ",\"latent\":true";
            s += ",\"category\":" + Q(m.category.empty() ? (cls.empty() ? "Calls" : cls) : m.category);
            if (!m.doc.empty()) s += ",\"doc\":" + Q(m.doc);
            return s + ",\"params\":" + params(m.params, cls) + "}";
        };
        for (const auto& kv : classes_) {
            for (const MethodInfo& m : kv.second.methods) fs += (fs.empty() ? "" : ",") + fn(m, kv.first);
            for (const EventInfo& e : kv.second.events)
                es += std::string(es.empty() ? "" : ",") + "{\"class\":" + Q(kv.first) + ",\"name\":" + Q(e.name) + ",\"params\":" + params(e.params, "") + "}";
        }
        for (const MethodInfo& m : functions_) fs += (fs.empty() ? "" : ",") + fn(m, "");
        for (const auto& kv : classes_) {   // `entity.As<Door>()`: a cast to every other class, null when the entity is not one (ScriptHost registers the natives)
            if (kv.first == "Entity") continue;
            fs += (fs.empty() ? "" : ",") + std::string("{\"name\":\"Entity.As<") + kv.first + ">\",\"ret\":\"Entity<" + kv.first + ">\",\"method\":true,\"pure\":true,\"category\":\"Cast\",\"title\":\"Cast To " + kv.first +
                  "\",\"doc\":\"The entity as a " + kv.first + ", or null when it is not one\",\"params\":[{\"name\":\"self\",\"type\":\"Entity\"}]}";
        }
        return "{\"functions\":[" + fs + "],\"events\":[" + es + "]}";
    }

private:
    static std::string Q(const std::string& s) {
        std::string o = "\"";
        for (char c : s) {
            if (c == '"' || c == '\\') { o += '\\'; o += c; }
            else if (c == '\n') o += "\\n";
            else if (static_cast<unsigned char>(c) < 0x20) o += ' ';
            else o += c;
        }
        return o + "\"";
    }
    std::map<std::string, ClassInfo> classes_;
    std::vector<MethodInfo> functions_;
};

// ---- registration helpers (what the macros call) ----------------------------------------------------------------------------------------
inline bool RegisterClass(const char* name, const char* base, const char* doc = "") {
    ClassInfo& c = Registry::Get().Class(name);
    c.base = base;
    if (doc && *doc) c.doc = doc;
    return true;
}

template <class F>
MethodInfo Describe(const char* name, const char* paramText, const char* doc, bool pure) {
    MethodInfo m;
    m.name = name;
    m.ret = TypeName<typename FnTraits<F>::Ret>::Get();
    m.pure = pure;
    m.doc = doc ? doc : "";
    const auto types = FnTraits<F>::Types();
    const auto names = ParseParamText(paramText ? paramText : "");
    for (size_t i = 0; i < types.size(); ++i) {
        ParamInfo p;
        p.type = types[i];
        p.name = i < names.size() && !names[i].first.empty() ? names[i].first : "arg" + std::to_string(i);
        if (i < names.size()) p.defaultText = names[i].second;
        m.params.push_back(std::move(p));
    }
    return m;
}

template <class F> bool RegisterMethod(const char* cls, const char* name, const char* params, const char* doc, bool pure, F fn) {
    MethodInfo m = Describe<F>(name, params, doc, pure);
    m.invoke = MakeInvoker(fn);
    Registry::Get().Class(cls).methods.push_back(std::move(m));
    return true;
}

// Registration through a describe function: the member pointer is taken inside a static member function (complete-class context), never in
// the class body itself. A pointer to a virtual member taken while the class is still incomplete gets a wrong vtable index with MSVC.
inline bool RegisterMethodInfo(const char* cls, MethodInfo (*describe)()) {
    Registry::Get().Class(cls).methods.push_back(describe());
    return true;
}

template <class F> bool RegisterFunction(const char* name, const char* params, const char* doc, bool pure, F fn) {
    MethodInfo m = Describe<F>(name, params, doc, pure);
    m.invoke = MakeInvoker(fn);
    Registry::Get().AddFunction(std::move(m));
    return true;
}

template <class Sig> struct EventSig;
template <class... A> struct EventSig<void(A...)> {
    static std::vector<std::string> Types() { return {TypeName<A>::Get()...}; }
};

// ---- events, C++ side ---------------------------------------------------------------------------------------------------------------
// `OnBlocked(other, 12.f);` fires it. The script event system subscribes through the same interface (a later step).
template <class Sig> class Event;
template <class... A> class Event<void(A...)> {
public:
    using Handler = std::function<void(A...)>;
    int Subscribe(Handler h) { handlers_.push_back({++next_, std::move(h), false}); return next_; }
    int SubscribeOnce(Handler h) { handlers_.push_back({++next_, std::move(h), true}); return next_; }
    bool Cancel(int id) {
        for (size_t i = 0; i < handlers_.size(); ++i) if (handlers_[i].id == id) { handlers_.erase(handlers_.begin() + static_cast<long>(i)); return true; }
        return false;
    }
    void operator()(A... args) {
        auto copy = handlers_;   // handlers may subscribe or cancel while running
        for (auto it = handlers_.begin(); it != handlers_.end();) it = it->once ? handlers_.erase(it) : it + 1;
        for (auto& h : copy) h.fn(args...);
    }
    size_t Count() const { return handlers_.size(); }
private:
    struct Entry { int id; Handler fn; bool once; };
    std::vector<Entry> handlers_;
    int next_ = 0;
};

template <class C, class... A>
EventInfo DescribeEvent(const char* name, const char* paramText, Event<void(A...)> C::* pm) {
    EventInfo e;
    e.name = name;
    const auto types = EventSig<void(A...)>::Types();
    const auto names = ParseParamText(paramText ? paramText : "");
    for (size_t i = 0; i < types.size(); ++i) e.params.push_back({i < names.size() && !names[i].first.empty() ? names[i].first : "arg" + std::to_string(i), types[i], ""});
    if constexpr ((Marshal<std::decay_t<A>>::ok && ...)) {
        e.subscribe = [pm](void* self, std::function<void(const uint64_t*)> fn, bool once) {
            Event<void(A...)>& ev = static_cast<C*>(self)->*pm;
            auto h = [fn](A... a) {
                uint64_t v[(0 + ... + Marshal<std::decay_t<A>>::Slots) + 1] = {};
                uint64_t* w = v;
                (Marshal<std::decay_t<A>>::Write(w, a), ...);
                fn(v);
            };
            return once ? ev.SubscribeOnce(h) : ev.Subscribe(h);
        };
        e.cancel = [pm](void* self, int id) { return (static_cast<C*>(self)->*pm).Cancel(id); };
    }
    return e;
}
inline bool RegisterEventInfo(const char* cls, EventInfo (*describe)()) {
    Registry::Get().Class(cls).events.push_back(describe());
    return true;
}

} // namespace rs

// ---- macros ---------------------------------------------------------------------------------------------------------------------------
#define RS_CAT_(a, b) a##b
#define RS_CAT(a, b) RS_CAT_(a, b)

// first line of a class: script type name and static base
#define RS_CLASS(Self, Base) \
    using RsSelf = Self; \
    static const char* RsClassName() { return #Self; } \
    virtual const char* RsDynamicClassName() const { return #Self; } \
    static inline const bool RS_CAT(rs_class_, Self) = ::rs::RegisterClass(#Self, #Base)

// Same, with a script name different from the C++ class: RS_CLASS_AS(MovebleBrush, Door, Entity) is `Door` in scripts.
#define RS_CLASS_AS(Self, ScriptName, Base) \
    using RsSelf = Self; \
    static const char* RsClassName() { return #ScriptName; } \
    virtual const char* RsDynamicClassName() const { return #ScriptName; } \
    static inline const bool RS_CAT(rs_class_, ScriptName) = ::rs::RegisterClass(#ScriptName, #Base)

// An event without payload. (RS_EVENT with an empty list breaks the traditional MSVC preprocessor, hence a separate name.)
#define RS_EVENT_IMPL(Name, ParamText, Sig) \
    ::rs::Event<Sig> Name; \
    static ::rs::EventInfo RS_CAT(rs_describe_event_, Name)() { return ::rs::DescribeEvent(#Name, ParamText, &RsSelf::Name); } \
    static inline const bool RS_CAT(rs_event_, Name) = ::rs::RegisterEventInfo(RsClassName(), &RS_CAT(rs_describe_event_, Name))

#define RS_EVENT0(Name) RS_EVENT_IMPL(Name, "", void())

// An event with payload: RS_EVENT(OnBlocked, Entity* blocker, float force)
#define RS_EVENT(Name, ...) RS_EVENT_IMPL(Name, #__VA_ARGS__, void(__VA_ARGS__))

#define RS_METHOD_IMPL(Name, ParamText, Doc, Pure) \
    static ::rs::MethodInfo RS_CAT(rs_describe_, Name)() { \
        auto pmf = &RsSelf::Name; \
        ::rs::MethodInfo m = ::rs::Describe<decltype(pmf)>(#Name, ParamText, Doc, Pure); \
        m.invoke = ::rs::MakeInvoker(pmf); \
        return m; \
    } \
    static inline const bool RS_CAT(rs_method_, Name) = ::rs::RegisterMethodInfo(RsClassName(), &RS_CAT(rs_describe_, Name))

#define RS_METHOD(Name, ParamText, Doc) RS_METHOD_IMPL(Name, ParamText, Doc, false)
#define RS_PURE_METHOD(Name, ParamText, Doc) RS_METHOD_IMPL(Name, ParamText, Doc, true)

// at namespace scope
#define RS_FUNCTION(Name, ParamText, Doc) \
    static const bool RS_CAT(rs_function_, Name) = ::rs::RegisterFunction(#Name, ParamText, Doc, false, &Name)

#define RS_PURE_FUNCTION(Name, ParamText, Doc) \
    static const bool RS_CAT(rs_function_, Name) = ::rs::RegisterFunction(#Name, ParamText, Doc, true, &Name)
