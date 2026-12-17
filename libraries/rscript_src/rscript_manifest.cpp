// rscript_manifest.cpp - registry manifest: JSON export / import of the native contract (handle families, structs, enums,
// natives with parameter names, defaults, effects, async policy and callback signatures, extern globals).
//
// A tool that has no host code (an editor, a node-graph compiler) imports the manifest into a plain Engine and compiles scripts
// against it. The imported registry has the same Signature() as the live one, so the modules it produces load and run in the
// real engine. Imported natives have no implementation: CreateInstance refuses a module that calls one.
#ifndef RSCRIPT_INTERNAL
#define RSCRIPT_INTERNAL
#endif
#include "../rscript.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>

namespace rscript {

namespace {

constexpr int kManifestFormat = 1;

// ---- JSON value and parser (just enough for the manifest) ---------------------------------------------------------------
struct Json {
    enum class Type { Null, Bool, Number, String, Array, Object } type = Type::Null;
    bool b = false;
    int64_t i = 0;
    double d = 0;
    bool isInt = false;
    std::string s;
    std::vector<Json> items;
    std::string name;             // the key, when this value is a member of an object
    std::vector<Json> members;

    const Json* Get(const char* key) const {
        for (const Json& m : members) if (m.name == key) return &m;
        return nullptr;
    }
    std::string Str(const char* key, const std::string& def = std::string()) const {
        const Json* v = Get(key);
        return v && v->type == Type::String ? v->s : def;
    }
    int64_t Int(const char* key, int64_t def = 0) const {
        const Json* v = Get(key);
        return v && v->type == Type::Number ? (v->isInt ? v->i : static_cast<int64_t>(v->d)) : def;
    }
    bool Bool(const char* key, bool def = false) const {
        const Json* v = Get(key);
        return v && v->type == Type::Bool ? v->b : def;
    }
    const std::vector<Json>& Arr(const char* key) const {
        static const std::vector<Json> none;
        const Json* v = Get(key);
        return v && v->type == Type::Array ? v->items : none;
    }
};

class JsonParser {
public:
    JsonParser(const std::string& t) : t_(t) {}
    bool Parse(Json& out, std::string& err) {
        Skip();
        if (!Value(out, 0)) { err = err_ + " (offset " + std::to_string(p_) + ")"; return false; }
        Skip();
        if (p_ != t_.size()) { err = "unexpected text after the manifest (offset " + std::to_string(p_) + ")"; return false; }
        return true;
    }

private:
    const std::string& t_;
    size_t p_ = 0;
    std::string err_;

    void Skip() { while (p_ < t_.size() && std::isspace(static_cast<unsigned char>(t_[p_]))) ++p_; }
    bool Fail(const std::string& m) { if (err_.empty()) err_ = m; return false; }
    bool Lit(const char* w) {
        const size_t n = std::char_traits<char>::length(w);
        if (t_.compare(p_, n, w) != 0) return false;
        p_ += n;
        return true;
    }
    bool Str(std::string& out) {
        if (p_ >= t_.size() || t_[p_] != '"') return Fail("expected a string");
        ++p_;
        out.clear();
        while (p_ < t_.size() && t_[p_] != '"') {
            char c = t_[p_++];
            if (c != '\\') { out += c; continue; }
            if (p_ >= t_.size()) return Fail("unterminated escape");
            c = t_[p_++];
            switch (c) {
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case 'r': out += '\r'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'u': {
                    if (p_ + 4 > t_.size()) return Fail("bad \\u escape");
                    unsigned v = 0;
                    for (int k = 0; k < 4; ++k) {
                        const char h = t_[p_++];
                        v = v * 16 + static_cast<unsigned>(std::isdigit(static_cast<unsigned char>(h)) ? h - '0' : (std::tolower(static_cast<unsigned char>(h)) - 'a' + 10));
                    }
                    if (v < 0x80) out += static_cast<char>(v);
                    else if (v < 0x800) { out += static_cast<char>(0xC0 | (v >> 6)); out += static_cast<char>(0x80 | (v & 0x3F)); }
                    else { out += static_cast<char>(0xE0 | (v >> 12)); out += static_cast<char>(0x80 | ((v >> 6) & 0x3F)); out += static_cast<char>(0x80 | (v & 0x3F)); }
                    break;
                }
                default: return Fail("bad escape");
            }
        }
        if (p_ >= t_.size()) return Fail("unterminated string");
        ++p_;
        return true;
    }
    bool Value(Json& v, int depth) {
        if (depth > 32) return Fail("nesting too deep");
        Skip();
        if (p_ >= t_.size()) return Fail("unexpected end");
        const char c = t_[p_];
        if (c == '{') {
            ++p_;
            v.type = Json::Type::Object;
            Skip();
            if (p_ < t_.size() && t_[p_] == '}') { ++p_; return true; }
            while (true) {
                Skip();
                std::string key;
                if (!Str(key)) return false;
                Skip();
                if (p_ >= t_.size() || t_[p_] != ':') return Fail("expected ':'");
                ++p_;
                Json child;
                if (!Value(child, depth + 1)) return false;
                child.name = std::move(key);
                v.members.push_back(std::move(child));
                Skip();
                if (p_ < t_.size() && t_[p_] == ',') { ++p_; continue; }
                if (p_ < t_.size() && t_[p_] == '}') { ++p_; return true; }
                return Fail("expected ',' or '}'");
            }
        }
        if (c == '[') {
            ++p_;
            v.type = Json::Type::Array;
            Skip();
            if (p_ < t_.size() && t_[p_] == ']') { ++p_; return true; }
            while (true) {
                Json child;
                if (!Value(child, depth + 1)) return false;
                v.items.push_back(std::move(child));
                Skip();
                if (p_ < t_.size() && t_[p_] == ',') { ++p_; continue; }
                if (p_ < t_.size() && t_[p_] == ']') { ++p_; return true; }
                return Fail("expected ',' or ']'");
            }
        }
        if (c == '"') { v.type = Json::Type::String; return Str(v.s); }
        if (Lit("true")) { v.type = Json::Type::Bool; v.b = true; return true; }
        if (Lit("false")) { v.type = Json::Type::Bool; v.b = false; return true; }
        if (Lit("null")) { v.type = Json::Type::Null; return true; }
        if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
            const size_t start = p_;
            ++p_;
            bool real = false;
            while (p_ < t_.size() && (std::isdigit(static_cast<unsigned char>(t_[p_])) || t_[p_] == '.' || t_[p_] == 'e' || t_[p_] == 'E' || t_[p_] == '+' || t_[p_] == '-')) {
                if (t_[p_] == '.' || t_[p_] == 'e' || t_[p_] == 'E') real = true;
                ++p_;
            }
            const std::string num = t_.substr(start, p_ - start);
            v.type = Json::Type::Number;
            v.isInt = !real;
            if (real) v.d = std::strtod(num.c_str(), nullptr);
            else v.i = static_cast<int64_t>(std::strtoll(num.c_str(), nullptr, 10));
            return true;
        }
        return Fail("unexpected character");
    }
};

// ---- JSON writer ------------------------------------------------------------------------------------------------------------
std::string Q(const std::string& s) {
    std::string o = "\"";
    for (const char ch : s) {
        const unsigned char c = static_cast<unsigned char>(ch);
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\t': o += "\\t"; break;
            case '\r': o += "\\r"; break;
            default:
                if (c < 0x20) { char buf[8]; std::snprintf(buf, sizeof buf, "\\u%04x", c); o += buf; }
                else o += ch;
        }
    }
    return o + "\"";
}
const char* B(bool v) { return v ? "true" : "false"; }

const char* PolicyName(AsyncSavePolicy p) {
    switch (p) {
        case AsyncSavePolicy::RejectSave: return "RejectSave";
        case AsyncSavePolicy::WaitForCompletion: return "WaitForCompletion";
        case AsyncSavePolicy::RestartOnLoad: return "RestartOnLoad";
        case AsyncSavePolicy::SnapshotAndRestore: return "SnapshotAndRestore";
        case AsyncSavePolicy::CancelOnSave: return "CancelOnSave";
    }
    return "RejectSave";
}
bool PolicyFromName(const std::string& n, AsyncSavePolicy& out) {
    for (const AsyncSavePolicy p : {AsyncSavePolicy::RejectSave, AsyncSavePolicy::WaitForCompletion, AsyncSavePolicy::RestartOnLoad, AsyncSavePolicy::SnapshotAndRestore, AsyncSavePolicy::CancelOnSave})
        if (n == PolicyName(p)) { out = p; return true; }
    return false;
}
const char* DomainName(ThreadDomain d) {
    switch (d) {
        case ThreadDomain::Any: return "Any";
        case ThreadDomain::Owner: return "Owner";
        case ThreadDomain::Main: return "Main";
        case ThreadDomain::Render: return "Render";
        case ThreadDomain::Physics: return "Physics";
    }
    return "Owner";
}
bool DomainFromName(const std::string& n, ThreadDomain& out) {
    for (const ThreadDomain d : {ThreadDomain::Any, ThreadDomain::Owner, ThreadDomain::Main, ThreadDomain::Render, ThreadDomain::Physics})
        if (n == DomainName(d)) { out = d; return true; }
    return false;
}

std::string Hex(uint64_t v) {
    char buf[24];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(v));
    return buf;
}

}  // namespace

namespace {
const char* const kAngleNames[] = {"Radians", "Degrees"};
const char* const kSenseNames[] = {"Standard", "Reversed"};
const char* const kEulerNames[] = {"XYZ", "XZY", "YXZ", "YZX", "ZXY", "ZYX"};
const char* const kLayoutNames[] = {"ColumnVectors", "RowVectors"};
const char* const kClipNames[] = {"MinusOneToOne", "ZeroToOne"};
const char* const kViewNames[] = {"NegativeZ", "PositiveZ"};
template <class E, size_t N> const char* NameOf(const char* const (&names)[N], E v) { return names[static_cast<size_t>(v)]; }
template <class E, size_t N> bool FromName(const char* const (&names)[N], const std::string& s, E& out) {
    for (size_t i = 0; i < N; ++i) if (s == names[i]) { out = static_cast<E>(i); return true; }
    return false;
}
std::string FloatText(float v) { char buf[32]; std::snprintf(buf, sizeof buf, "%.9g", static_cast<double>(v)); return buf; }
std::string AxisJson(const MathConvention::Axis& a) { return "[" + FloatText(a.x) + ", " + FloatText(a.y) + ", " + FloatText(a.z) + "]"; }
std::string ConventionJson(const MathConvention& c) {
    return "{\"right\": " + AxisJson(c.right) + ", \"up\": " + AxisJson(c.up) + ", \"forward\": " + AxisJson(c.forward) +
           ", \"angles\": " + Q(NameOf(kAngleNames, c.angles)) + ", \"rotation\": " + Q(NameOf(kSenseNames, c.rotation)) +
           ", \"eulerOrder\": " + Q(NameOf(kEulerNames, c.eulerOrder)) + ", \"matrices\": " + Q(NameOf(kLayoutNames, c.matrices)) +
           ", \"clipDepth\": " + Q(NameOf(kClipNames, c.clipDepth)) + ", \"viewForward\": " + Q(NameOf(kViewNames, c.viewForward)) + "}";
}
bool AxisFromJson(const Json* j, MathConvention::Axis& out) {
    if (!j || j->type != Json::Type::Array || j->items.size() != 3) return false;
    float v[3];
    for (size_t k = 0; k < 3; ++k) {
        const Json& n = j->items[k];
        if (n.type != Json::Type::Number) return false;
        v[k] = static_cast<float>(n.isInt ? static_cast<double>(n.i) : n.d);
    }
    out.x = v[0]; out.y = v[1]; out.z = v[2];
    return true;
}
bool ConventionFromJson(const Json& j, MathConvention& c, std::string& error) {
    if (!AxisFromJson(j.Get("right"), c.right) || !AxisFromJson(j.Get("up"), c.up) || !AxisFromJson(j.Get("forward"), c.forward)) { error = "an axis is not an array of three numbers"; return false; }
    if (!FromName(kAngleNames, j.Str("angles"), c.angles) || !FromName(kSenseNames, j.Str("rotation"), c.rotation) || !FromName(kEulerNames, j.Str("eulerOrder"), c.eulerOrder) ||
        !FromName(kLayoutNames, j.Str("matrices"), c.matrices) || !FromName(kClipNames, j.Str("clipDepth"), c.clipDepth) || !FromName(kViewNames, j.Str("viewForward"), c.viewForward)) {
        error = "an unknown enumerator name";
        return false;
    }
    return true;
}
}  // namespace

std::string Engine::ExportManifest() const {
    const NativeRegistry& r = registry_;
    std::string o = "{\n";
    o += "  \"format\": " + std::to_string(kManifestFormat) + ",\n";
    o += "  \"signature\": " + Q(Hex(r.Signature())) + ",\n";
    o += "  \"fingerprint\": " + Q(RegistryFingerprint()) + ",\n";
    o += "  \"mathConvention\": " + ConventionJson(mathConvention_) + ",\n";

    o += "  \"handles\": [";
    for (size_t i = builtin_.handles; i < r.handles.size(); ++i) {
        const HandleTypeInfo& h = r.handles[i];
        o += std::string(i > builtin_.handles ? "," : "") + "\n    {\"name\": " + Q(h.name) + ", \"family\": " + Q(h.family) + ", \"member\": " + Q(h.member) +
             ", \"base\": " + Q(h.base) + ", \"persistable\": " + B(h.persistable) + ", \"sendable\": " + B(h.sendable) + "}";
    }
    o += "\n  ],\n";

    o += "  \"structs\": [";
    for (size_t i = builtin_.structs; i < r.structs.size(); ++i) {
        const StructTypeInfo& s = r.structs[i];
        o += std::string(i > builtin_.structs ? "," : "") + "\n    {\"name\": " + Q(s.name) + ", \"fields\": [";
        for (size_t k = 0; k < s.fields.size(); ++k) o += std::string(k ? ", " : "") + "{\"name\": " + Q(s.fields[k].name) + ", \"type\": " + Q(s.fields[k].type) + "}";
        o += "]}";
    }
    o += "\n  ],\n";

    o += "  \"enums\": [";
    for (size_t i = builtin_.enums; i < r.enums.size(); ++i) {
        const EnumTypeInfo& e = r.enums[i];
        o += std::string(i > builtin_.enums ? "," : "") + "\n    {\"name\": " + Q(e.name) + ", \"underlying\": " + Q(e.underlying) + ", \"flags\": " + B(e.flags) + ", \"enumerators\": [";
        for (size_t k = 0; k < e.enumerators.size(); ++k) o += std::string(k ? ", " : "") + "{\"name\": " + Q(e.enumerators[k].name) + ", \"value\": " + std::to_string(e.enumerators[k].value) + "}";
        o += "], \"renames\": {";
        bool first = true;
        for (const auto& kv : e.renames) { o += std::string(first ? "" : ", ") + Q(kv.first) + ": " + Q(kv.second); first = false; }
        o += "}, \"fallback\": " + Q(e.fallback) + "}";
    }
    o += "\n  ],\n";

    o += "  \"externs\": [";
    for (size_t i = builtin_.externs; i < r.externs.size(); ++i) {
        const ExternGlobalInfo& e = r.externs[i];
        o += std::string(i > builtin_.externs ? "," : "") + "\n    {\"name\": " + Q(e.name) + ", \"type\": " + Q(e.type) + ", \"writable\": " + B(static_cast<bool>(e.write)) + "}";
    }
    o += "\n  ],\n";

    // Natives are listed sorted by name and signature, not in registration order: registration order depends on link order and static
    // initialisation, and a manifest that is committed or diffed must not change when nothing else did.
    std::vector<const NativeFunction*> sorted;
    for (size_t i = builtin_.natives; i < r.natives.size(); ++i) sorted.push_back(&r.natives[i]);
    std::stable_sort(sorted.begin(), sorted.end(), [](const NativeFunction* a, const NativeFunction* b) {
        return a->name != b->name ? a->name < b->name : a->signature < b->signature;
    });
    o += "  \"natives\": [";
    for (size_t i = 0; i < sorted.size(); ++i) {
        const NativeFunction& n = *sorted[i];
        o += std::string(i > 0 ? "," : "") + "\n    {\"name\": " + Q(n.name) + ", \"signature\": " + Q(n.signature) + ",\n     \"params\": [";
        for (size_t k = 0; k < n.paramTypes.size(); ++k) {
            const std::string pn = k < n.paramNames.size() ? n.paramNames[k] : std::string();
            const std::string pd = k < n.paramDefaults.size() ? n.paramDefaults[k] : std::string();
            o += std::string(k ? ", " : "") + "{\"type\": " + Q(n.paramTypes[k]) + ", \"name\": " + Q(pn) + ", \"default\": " + Q(pd);
            std::vector<CallbackSig> cbs;
            if (ParseCallbackTypeName(n.paramTypes[k], cbs)) {   // the accepted handler signatures, spelled out for tools
                o += ", \"callback\": [";
                for (size_t c = 0; c < cbs.size(); ++c) o += std::string(c ? ", " : "") + Q(cbs[c].Text());
                o += "]";
            }
            o += "}";
        }
        o += "], \"returns\": " + Q(n.retType) + ",\n     \"domain\": " + Q(DomainName(n.info.domain)) + ", \"effects\": " + std::to_string(n.info.effects) +
             ", \"pure\": " + B(n.info.pure) + ", \"deterministic\": " + B(n.info.deterministic);
        if (n.async) {
            o += ", \"async\": {\"operationTypeId\": " + std::to_string(n.async->operationTypeId) + ", \"schemaVersion\": " + std::to_string(n.async->schemaVersion) +
                 ", \"policy\": " + Q(PolicyName(n.async->policy)) + "}";
        }
        if (!n.doc.empty()) o += ", \"doc\": " + Q(n.doc);
        if (!n.category.empty()) o += ", \"category\": " + Q(n.category);
        o += "}";
    }
    o += "\n  ]\n}\n";
    return o;
}

bool Engine::ImportManifest(const std::string& json, std::string* error) {
    std::string err;
    auto fail = [&](const std::string& m) { if (error) *error = m; return false; };
    Json root;
    if (!JsonParser(json).Parse(root, err)) return fail("manifest is not valid JSON: " + err);
    if (root.type != Json::Type::Object) return fail("manifest must be a JSON object");
    if (root.Int("format", -1) != kManifestFormat) return fail("unsupported manifest format " + std::to_string(root.Int("format", -1)) + " (expected " + std::to_string(kManifestFormat) + ")");

    {   // first registration wins, so importing into an engine that already has host registrations would end in a confusing signature mismatch
        const NativeRegistry& cur = registry_;
        const size_t hostRegs = (cur.natives.size() - builtin_.natives) + (cur.handles.size() - builtin_.handles) + (cur.externs.size() - builtin_.externs) +
                                (cur.structs.size() - builtin_.structs) + (cur.enums.size() - builtin_.enums);
        if (hostRegs > 0) return fail("ImportManifest needs a fresh Engine: this one already has " + std::to_string(hostRegs) + " host registration(s); import before registering anything, or use a new Engine");
    }
    const MathConvention savedConvention = mathConvention_;
    bool conventionChanged = false;
    if (const Json* mc = root.Get("mathConvention")) {   // the libraries <math/...> are generated from it: scripts compile differently under another one
        MathConvention c;
        std::string cerr;
        if (mc->type != Json::Type::Object || !ConventionFromJson(*mc, c, cerr)) return fail("the manifest's mathConvention is invalid" + (cerr.empty() ? std::string() : ": " + cerr));
        if (!SetMathConvention(c, &cerr)) return fail("the manifest's mathConvention is rejected: " + cerr);
        conventionChanged = true;
    }
    NativeRegistry& r = registry_;
    const size_t nNat = r.natives.size(), nHan = r.handles.size(), nExt = r.externs.size(), nStr = r.structs.size(), nEnu = r.enums.size();
    auto rollback = [&]() {
        if (conventionChanged) SetMathConvention(savedConvention);
        while (r.natives.size() > nNat) r.natives.pop_back();
        while (r.handles.size() > nHan) r.handles.pop_back();
        while (r.externs.size() > nExt) r.externs.pop_back();
        while (r.structs.size() > nStr) r.structs.pop_back();
        while (r.enums.size() > nEnu) r.enums.pop_back();
        for (auto it = r.byName.begin(); it != r.byName.end();) {
            auto& v = it->second;
            while (!v.empty() && static_cast<size_t>(v.back()) >= nNat) v.pop_back();
            it = v.empty() ? r.byName.erase(it) : std::next(it);
        }
    };
    auto bad = [&](const std::string& m) { rollback(); return fail(m); };

    for (const Json& j : root.Arr("handles")) {
        HandleTypeInfo h;
        h.name = j.Str("name");
        if (h.name.empty()) return bad("a handle entry has no name");
        h.family = j.Str("family");
        h.member = j.Str("member");
        h.base = j.Str("base");
        h.persistable = j.Bool("persistable");
        h.sendable = j.Bool("sendable");
        AddHandle(std::move(h));
    }
    for (const Json& j : root.Arr("structs")) {
        StructTypeInfo s;
        s.name = j.Str("name");
        if (s.name.empty()) return bad("a struct entry has no name");
        for (const Json& f : j.Arr("fields")) s.fields.push_back({f.Str("name"), f.Str("type")});
        AddStruct(std::move(s));
    }
    for (const Json& j : root.Arr("enums")) {
        EnumTypeInfo e;
        e.name = j.Str("name");
        if (e.name.empty()) return bad("an enum entry has no name");
        e.underlying = j.Str("underlying", "int32");
        e.flags = j.Bool("flags");
        for (const Json& v : j.Arr("enumerators")) { EnumValue ev; ev.name = v.Str("name"); ev.value = v.Int("value"); e.enumerators.push_back(std::move(ev)); }
        if (const Json* rn = j.Get("renames")) for (const Json& m : rn->members) e.renames[m.name] = m.s;
        e.fallback = j.Str("fallback");
        AddEnum(std::move(e));
    }
    for (const Json& j : root.Arr("externs")) {
        ExternGlobalInfo e;
        e.name = j.Str("name");
        e.type = j.Str("type");
        if (e.name.empty()) return bad("an extern entry has no name");
        if (j.Bool("writable")) e.write = [](NativeCall&, Slot) { return false; };   // only its presence matters (read-write vs read-only)
        AddExtern(std::move(e));
    }
    for (const Json& j : root.Arr("natives")) {
        NativeFunction nf;
        nf.name = j.Str("name");
        if (nf.name.empty()) return bad("a native entry has no name");
        for (const Json& p : j.Arr("params")) {
            nf.paramTypes.push_back(p.Str("type"));
            nf.paramNames.push_back(p.Str("name"));
            nf.paramDefaults.push_back(p.Str("default"));
        }
        nf.retType = j.Str("returns", "void");
        nf.signature = detail::CanonicalSignature(nf.name, nf.paramTypes, nf.retType);
        const std::string given = j.Str("signature");
        if (!given.empty() && given != nf.signature) return bad("native '" + nf.name + "': the signature '" + given + "' does not match its parameter types ('" + nf.signature + "')");
        if (!DomainFromName(j.Str("domain", "Owner"), nf.info.domain)) return bad("native '" + nf.name + "': unknown thread domain '" + j.Str("domain") + "'");
        nf.info.effects = static_cast<uint32_t>(j.Int("effects", kFxWritesWorld));
        nf.info.pure = j.Bool("pure");
        nf.info.deterministic = j.Bool("deterministic");
        if (const Json* a = j.Get("async")) {
            auto ai = std::make_shared<NativeAsyncInfo>();
            ai->operationTypeId = static_cast<uint32_t>(a->Int("operationTypeId"));
            ai->schemaVersion = static_cast<uint32_t>(a->Int("schemaVersion", 1));
            if (!PolicyFromName(a->Str("policy", "RejectSave"), ai->policy)) return bad("native '" + nf.name + "': unknown async policy '" + a->Str("policy") + "'");
            nf.async = std::move(ai);
        }
        nf.doc = j.Str("doc");
        nf.category = j.Str("category");
        if (r.FindBySignature(nf.signature)) continue;   // first registration wins, as for host registrations
        r.natives.push_back(std::move(nf));
        r.byName[r.natives.back().name].push_back(static_cast<int>(r.natives.size() - 1));
    }

    const std::string sig = root.Str("signature");
    if (!sig.empty() && sig != Hex(r.Signature()))
        return bad("the imported registry does not reproduce the manifest's registry signature (the standard library or earlier registrations of this engine differ from the exporting engine); nothing was imported");
    const std::string fp = root.Str("fingerprint");
    if (!fp.empty() && fp != RegistryFingerprint())
        return bad("the imported registry does not reproduce the manifest's fingerprint (the file was edited by hand, or written by an exporter of a different version); nothing was imported");
    return true;
}

std::string Engine::RegistryFingerprint() const {
    const NativeRegistry& r = registry_;
    const uint64_t key = (static_cast<uint64_t>(r.natives.size()) << 40) ^ (static_cast<uint64_t>(r.handles.size()) << 28) ^ (static_cast<uint64_t>(r.structs.size()) << 20) ^
                         (static_cast<uint64_t>(r.enums.size()) << 12) ^ (static_cast<uint64_t>(r.externs.size()) << 4) ^ (static_cast<uint64_t>(configGeneration_) * 0x9e3779b97f4a7c15ull) ^
                         builtinLibs_.size();
    std::lock_guard<std::mutex> lock(fingerprintMutex_);
    if (!fingerprintCache_.empty() && fingerprintKey_ == key) return fingerprintCache_;
    std::vector<std::string> items;
    for (size_t i = builtin_.natives; i < r.natives.size(); ++i) {
        const NativeFunction& n = r.natives[i];
        std::string t = "native|" + n.name + "|" + n.signature + "|" + n.retType + "|" + DomainName(n.info.domain) + "|" + std::to_string(n.info.effects) +
                        (n.info.pure ? "|pure" : "|-") + (n.info.deterministic ? "|det" : "|-");
        for (size_t k = 0; k < n.paramTypes.size(); ++k)   // names and defaults are compiled into call sites (named arguments, default values)
            t += "|" + n.paramTypes[k] + "=" + (k < n.paramNames.size() ? n.paramNames[k] : std::string()) + "=" + (k < n.paramDefaults.size() ? n.paramDefaults[k] : std::string());
        if (n.async) t += "|async=" + std::to_string(n.async->operationTypeId) + ":" + std::to_string(n.async->schemaVersion) + ":" + PolicyName(n.async->policy);
        items.push_back(std::move(t));
    }
    for (size_t i = builtin_.handles; i < r.handles.size(); ++i) {
        const HandleTypeInfo& h = r.handles[i];
        items.push_back("handle|" + h.name + "|" + h.family + "|" + h.member + "|" + h.base + (h.persistable ? "|persist" : "|-") + (h.sendable ? "|send" : "|-"));
    }
    for (size_t i = builtin_.structs; i < r.structs.size(); ++i) {
        const StructTypeInfo& s = r.structs[i];
        std::string t = "struct|" + s.name;
        for (const auto& f : s.fields) t += "|" + f.name + "=" + f.type;
        items.push_back(std::move(t));
    }
    for (size_t i = builtin_.enums; i < r.enums.size(); ++i) {
        const EnumTypeInfo& e = r.enums[i];
        std::string t = "enum|" + e.name + "|" + e.underlying + (e.flags ? "|flags" : "|-") + "|fallback=" + e.fallback;
        for (const auto& v : e.enumerators) t += "|" + v.name + "=" + std::to_string(v.value);
        std::vector<std::string> ren;
        for (const auto& kv : e.renames) ren.push_back(kv.first + ">" + kv.second);
        std::sort(ren.begin(), ren.end());
        for (const auto& s : ren) t += "|rename:" + s;
        items.push_back(std::move(t));
    }
    for (size_t i = builtin_.externs; i < r.externs.size(); ++i) {
        const ExternGlobalInfo& e = r.externs[i];
        items.push_back("extern|" + e.name + "|" + e.type + (e.write ? "|rw" : "|ro"));
    }
    // The builtin libraries are compiled into every script that includes them (and the math ones are generated from the convention), and
    // so is the compiler's view of the host: their text belongs to the fingerprint.
    items.push_back("math|" + ConventionJson(mathConvention_));
    for (const auto& kv : builtinLibs_) {
        const uint64_t a = HashBytes(kv.second.data(), kv.second.size()), b = HashBytes(kv.second.data(), kv.second.size(), 0x9e3779b97f4a7c15ull);
        items.push_back("lib|" + kv.first + "|" + std::to_string(kv.second.size()) + "|" + Hex(a) + Hex(b));
    }
    std::sort(items.begin(), items.end());
    uint64_t h1 = 0xcbf29ce484222325ull, h2 = 0x9e3779b97f4a7c15ull;   // two independent FNV-1a streams: 128 bits
    for (const auto& s : items) {
        h1 = HashBytes(s.data(), s.size(), h1);
        h1 = HashBytes("\n", 1, h1);
        h2 = HashBytes(s.data(), s.size(), h2);
        h2 = HashBytes("\n", 1, h2);
    }
    fingerprintCache_ = Hex(h1) + Hex(h2);
    fingerprintKey_ = key;
    return fingerprintCache_;
}

// ---- merged API file -------------------------------------------------------------------------------------------------------
namespace {
void CompactJson(const Json& v, std::string& o) {
    switch (v.type) {
        case Json::Type::Null: o += "null"; break;
        case Json::Type::Bool: o += B(v.b); break;
        case Json::Type::Number:
            if (v.isInt) o += std::to_string(v.i);
            else { char buf[40]; std::snprintf(buf, sizeof buf, "%.17g", v.d); o += buf; }
            break;
        case Json::Type::String: o += Q(v.s); break;
        case Json::Type::Array:
            o += "[";
            for (size_t i = 0; i < v.items.size(); ++i) { if (i) o += ", "; CompactJson(v.items[i], o); }
            o += "]";
            break;
        case Json::Type::Object:
            o += "{";
            for (size_t i = 0; i < v.members.size(); ++i) { if (i) o += ", "; o += Q(v.members[i].name) + ": "; CompactJson(v.members[i], o); }
            o += "}";
            break;
    }
}
}  // namespace

std::string MergeApiJson(const std::string& editorApi, const std::string& manifest, std::string* error) {
    auto fail = [&](const std::string& m) { if (error) *error = m; return std::string(); };
    Json a, b;
    std::string err;
    if (!JsonParser(editorApi).Parse(a, err)) return fail("the editor API is not valid JSON: " + err);
    if (!JsonParser(manifest).Parse(b, err)) return fail("the manifest is not valid JSON: " + err);
    if (a.type != Json::Type::Object || b.type != Json::Type::Object) return fail("both inputs must be JSON objects");
    for (const Json& m : a.members) {
        if (m.name == "schema") return fail("the editor API already has a \"schema\" key");
        if (b.Get(m.name.c_str())) return fail("both inputs have the key \"" + m.name + "\"");
    }
    if (b.Get("schema")) return fail("the manifest already has a \"schema\" key");
    std::string o = "{\n  \"schema\": 2";
    for (const Json* part : {&a, &b}) {
        for (const Json& m : part->members) {
            o += ",\n  " + Q(m.name) + ": ";
            if (m.type == Json::Type::Array && !m.items.empty()) {   // one element per line
                o += "[";
                for (size_t i = 0; i < m.items.size(); ++i) { o += std::string(i ? ",\n    " : "\n    "); CompactJson(m.items[i], o); }
                o += "\n  ]";
            } else {
                CompactJson(m, o);
            }
        }
    }
    return o + "\n}\n";
}

}  // namespace rscript
