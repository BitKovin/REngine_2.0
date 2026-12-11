// rscript_langservice.cpp - language service: editor / node-graph queries answered by the real checker.
//
// The service owns an analysed "prelude" (the API declarations and includes of a script). A question is turned into a one-line
// expression that is type checked by the compiler's own Checker inside a scratch function (see detail::SemaSession), so an
// editor can never accept what the compiler rejects, and operator overloads, conversions, overload ranking, defaults and
// explicit type arguments behave exactly as in a build.
#ifndef RSCRIPT_INTERNAL
#define RSCRIPT_INTERNAL
#endif
#include "../rscript.h"

#include <algorithm>
#include <set>
#include <unordered_map>

namespace rscript {

struct LanguageService::Impl {
    detail::DiagSink sink;
    detail::PPResult pp;
    std::unique_ptr<detail::SemaSession> session;
    std::vector<Diagnostic> diags;
    const NativeRegistry* registry = nullptr;
    bool ok = false;
    // Answers are memoized: the prelude never changes after creation, so a question has one answer. An editor asks the same
    // questions on every redraw. Bounded: the cache is dropped when it grows past kMaxCache entries.
    struct Answer { bool ok = false; std::string a, b; LsCall call; };
    std::unordered_map<std::string, Answer> cache;
    size_t hits = 0, misses = 0;
    static constexpr size_t kMaxCache = 8192;
    static std::string Key(char kind, std::initializer_list<const std::string*> parts, const std::vector<std::string>* args = nullptr) {
        std::string k(1, kind);
        for (const std::string* p : parts) { k += '\x1f'; k += *p; }
        if (args) for (const std::string& a : *args) { k += '\x1e'; k += a; }
        return k;
    }
    const Answer* Find(const std::string& key) { auto it = cache.find(key); if (it == cache.end()) { ++misses; return nullptr; } ++hits; return &it->second; }
    void Store(const std::string& key, Answer a) { if (cache.size() >= kMaxCache) cache.clear(); cache[key] = std::move(a); }
};

LanguageService::LanguageService() : impl_(new Impl()) {}
LanguageService::~LanguageService() = default;

namespace {

std::string LiteralText(const detail::Expr& e) {
    using EK = detail::EK;
    switch (e.kind) {
        case EK::IntLit: return std::to_string(e.ival);
        case EK::FloatLit: { char b[40]; std::snprintf(b, sizeof b, "%g", e.fval); return b; }
        case EK::BoolLit: return e.bval ? "true" : "false";
        case EK::StringLit: return "\"" + e.str + "\"";
        case EK::Unary: return e.a && (e.op == detail::Tok::Minus || e.op == detail::Tok::Plus) ? (e.op == detail::Tok::Minus ? "-" : "+") + LiteralText(*e.a) : std::string("...");
        case EK::Ident: case EK::Member: return e.kind == EK::Ident ? e.name : (e.a ? LiteralText(*e.a) + "." : std::string()) + e.name;
        default: return "...";
    }
}

std::string ArgText(size_t i, const std::string& type) { return type == "null" ? std::string("null") : "ls_a" + std::to_string(i); }

std::vector<std::pair<std::string, std::string>> ArgLocals(const std::vector<std::string>& argTypes) {
    std::vector<std::pair<std::string, std::string>> out;
    for (size_t i = 0; i < argTypes.size(); ++i) if (argTypes[i] != "null") out.push_back({"ls_a" + std::to_string(i), argTypes[i]});
    return out;
}

std::string ArgList(const std::vector<std::string>& argTypes) {
    std::string s;
    for (size_t i = 0; i < argTypes.size(); ++i) s += (i ? ", " : "") + ArgText(i, argTypes[i]);
    return s;
}

LsFunction FromNative(const NativeFunction& nf) {
    LsFunction f;
    f.name = nf.name;
    f.stableId = nf.signature;
    f.ret = nf.retType;
    f.native = true;
    f.async = nf.async != nullptr;
    f.doc = nf.doc;
    f.category = nf.category;
    for (size_t i = 0; i < nf.paramTypes.size(); ++i) {
        LsParam p;
        p.type = nf.paramTypes[i];
        if (i < nf.paramNames.size()) p.name = nf.paramNames[i];
        if (i < nf.paramDefaults.size()) p.defaultText = nf.paramDefaults[i];
        f.params.push_back(std::move(p));
    }
    return f;
}

}  // namespace

bool LanguageService::Ok() const { return impl_->ok; }
std::vector<std::pair<std::string, std::string>> LanguageService::ExcludedNatives() const { return impl_->session ? impl_->session->ExcludedNatives() : std::vector<std::pair<std::string, std::string>>(); }
const std::vector<Diagnostic>& LanguageService::Diagnostics() const { return impl_->diags; }
std::vector<std::string> LanguageService::Dependencies() const {
    std::vector<std::string> out;
    for (const auto& d : impl_->pp.deps) out.push_back(d.path);
    return out;
}

static bool RawCanonical(LanguageService::Impl& im, const std::string& type, std::string& canonical, std::string* error) {
    std::string err;
    if (type == "null") { canonical = "null"; return true; }
    const bool ok = im.session->Canonical(type, canonical, err);
    if (!ok && error) *error = err;
    return ok;
}

static bool RawConvertible(LanguageService::Impl& im, const std::string& from, const std::string& to, std::string* why) {
    std::string f = from, t, w;
    if (from != "null" && !im.session->Canonical(from, f, w)) { if (why) *why = w; return false; }
    if (!im.session->Canonical(to, t, w)) { if (why) *why = w; return false; }
    if (f == t) return true;
    const bool ok = im.session->Convertible(f, t, w);
    if (!ok && why) *why = w;
    return ok;
}

static bool RawBinary(LanguageService::Impl& im, const std::string& op, const std::string& lhs, const std::string& rhs, std::string& result, std::string* error) {
    static const std::set<std::string> ops = {"+", "-", "*", "/", "%", "&", "|", "^", "<<", ">>", "==", "!=", "<", ">", "<=", ">=", "&&", "||"};
    if (!ops.count(op)) { if (error) *error = "'" + op + "' is not a binary operator"; return false; }
    detail::LsSnippet s;
    s.locals.push_back({"ls_l", lhs});
    s.locals.push_back({"ls_r", rhs});
    s.text = std::string(lhs == "null" ? "null" : "ls_l") + " " + op + " " + (rhs == "null" ? "null" : "ls_r");
    if (lhs == "null") s.locals.erase(s.locals.begin());
    if (rhs == "null") s.locals.pop_back();
    const detail::LsSnippetResult r = im.session->Check(s);
    if (!r.ok) { if (error) *error = r.error; return false; }
    result = r.type;
    return true;
}

static bool RawUnary(LanguageService::Impl& im, const std::string& op, const std::string& operand, std::string& result, std::string* error) {
    static const std::set<std::string> ops = {"-", "+", "!", "~"};
    if (!ops.count(op)) { if (error) *error = "'" + op + "' is not a unary operator"; return false; }
    detail::LsSnippet s;
    s.locals.push_back({"ls_v", operand});
    s.text = op + "ls_v";
    const detail::LsSnippetResult r = im.session->Check(s);
    if (!r.ok) { if (error) *error = r.error; return false; }
    result = r.type;
    return true;
}

namespace {
LsFunction DescribeScriptFunction(const detail::SemaSession& sess, const detail::DiagSink& sink, int32_t index) {
    const detail::FuncSym& fs = sess.Out().funcs[static_cast<size_t>(index)];
    LsFunction f;
    f.name = fs.name;
    f.stableId = fs.stableId;
    f.ret = sess.Out().types.Name(fs.ret);
    f.coroutine = (fs.flags & kFnCoroutine) != 0;
    if (fs.decl) {
        f.file = sink.FileName(fs.decl->loc.source);
        f.line = fs.decl->loc.line;
    }
    for (size_t i = 0; i < fs.params.size(); ++i) {
        LsParam p;
        p.type = sess.Out().types.Name(fs.params[i]);
        if (fs.decl && i < fs.decl->params.size()) {
            p.name = fs.decl->params[i].name;
            if (fs.decl->params[i].defaultValue) p.defaultText = LiteralText(*fs.decl->params[i].defaultValue);
        }
        f.params.push_back(std::move(p));
    }
    return f;
}
}  // namespace

static bool FillCall(LanguageService::Impl& im, const detail::LsSnippetResult& r, LsCall& out) {
    out = LsCall();
    out.ok = r.ok;
    if (!r.ok) {
        out.error = r.error;
        for (const auto& n : r.notes) out.candidates.push_back(n.rfind("candidate: ", 0) == 0 ? n.substr(11) : n);
        return false;
    }
    if (r.funcIndex >= 0) out.function = DescribeScriptFunction(*im.session, im.sink, r.funcIndex);
    else if (r.native) out.function = FromNative(*r.native);
    out.argTypes = r.argTypes;
    out.result = r.type;
    return true;
}

static bool RawResolveCall(LanguageService::Impl& im, const std::string& name, const std::vector<std::string>& argTypes, LsCall& out) {
    detail::LsSnippet s;
    s.locals = ArgLocals(argTypes);
    s.text = name + "(" + ArgList(argTypes) + ")";
    return FillCall(im, im.session->Check(s), out);
}

static bool RawResolveMethod(LanguageService::Impl& im, const std::string& receiverType, const std::string& member, const std::vector<std::string>& argTypes, LsCall& out) {
    detail::LsSnippet s;
    s.locals.push_back({"ls_r", receiverType});
    for (auto& l : ArgLocals(argTypes)) s.locals.push_back(std::move(l));
    s.text = "ls_r." + member + "(" + ArgList(argTypes) + ")";
    return FillCall(im, im.session->Check(s), out);
}

// ---- memoizing public entry points ------------------------------------------------------------------------------------
bool LanguageService::CanonicalType(const std::string& type, std::string& canonical, std::string* error) {
    Impl& im = *impl_;
    const std::string key = Impl::Key('c', {&type});
    if (const Impl::Answer* a = im.Find(key)) { if (a->ok) canonical = a->a; else if (error) *error = a->b; return a->ok; }
    std::string err;
    const bool ok = RawCanonical(im, type, canonical, &err);
    Impl::Answer a; a.ok = ok; a.a = ok ? canonical : std::string(); a.b = err;
    im.Store(key, std::move(a));
    if (!ok && error) *error = err;
    return ok;
}

bool LanguageService::IsImplicitlyConvertible(const std::string& from, const std::string& to, std::string* why) {
    Impl& im = *impl_;
    const std::string key = Impl::Key('v', {&from, &to});
    if (const Impl::Answer* a = im.Find(key)) { if (!a->ok && why) *why = a->b; return a->ok; }
    std::string w;
    const bool ok = RawConvertible(im, from, to, &w);
    Impl::Answer a; a.ok = ok; a.b = w;
    im.Store(key, std::move(a));
    if (!ok && why) *why = w;
    return ok;
}

bool LanguageService::BinaryResult(const std::string& op, const std::string& lhs, const std::string& rhs, std::string& result, std::string* error) {
    Impl& im = *impl_;
    const std::string key = Impl::Key('b', {&op, &lhs, &rhs});
    if (const Impl::Answer* a = im.Find(key)) { if (a->ok) result = a->a; else if (error) *error = a->b; return a->ok; }
    std::string err;
    const bool ok = RawBinary(im, op, lhs, rhs, result, &err);
    Impl::Answer a; a.ok = ok; a.a = ok ? result : std::string(); a.b = err;
    im.Store(key, std::move(a));
    if (!ok && error) *error = err;
    return ok;
}

bool LanguageService::UnaryResult(const std::string& op, const std::string& operand, std::string& result, std::string* error) {
    Impl& im = *impl_;
    const std::string key = Impl::Key('u', {&op, &operand});
    if (const Impl::Answer* a = im.Find(key)) { if (a->ok) result = a->a; else if (error) *error = a->b; return a->ok; }
    std::string err;
    const bool ok = RawUnary(im, op, operand, result, &err);
    Impl::Answer a; a.ok = ok; a.a = ok ? result : std::string(); a.b = err;
    im.Store(key, std::move(a));
    if (!ok && error) *error = err;
    return ok;
}

bool LanguageService::ResolveCall(const std::string& name, const std::vector<std::string>& argTypes, LsCall& out) {
    Impl& im = *impl_;
    const std::string key = Impl::Key('f', {&name}, &argTypes);
    if (const Impl::Answer* a = im.Find(key)) { out = a->call; return a->ok; }
    const bool ok = RawResolveCall(im, name, argTypes, out);
    Impl::Answer a; a.ok = ok; a.call = out;
    im.Store(key, std::move(a));
    return ok;
}

bool LanguageService::ResolveMethod(const std::string& receiverType, const std::string& member, const std::vector<std::string>& argTypes, LsCall& out) {
    Impl& im = *impl_;
    const std::string key = Impl::Key('m', {&receiverType, &member}, &argTypes);
    if (const Impl::Answer* a = im.Find(key)) { out = a->call; return a->ok; }
    const bool ok = RawResolveMethod(im, receiverType, member, argTypes, out);
    Impl::Answer a; a.ok = ok; a.call = out;
    im.Store(key, std::move(a));
    return ok;
}

void LanguageService::ClearCache() { impl_->cache.clear(); impl_->hits = impl_->misses = 0; }
LanguageService::CacheStats LanguageService::Stats() const { return {impl_->hits, impl_->misses, impl_->cache.size()}; }

LsDeclarations LanguageService::Declarations() const {
    LsDeclarations d;
    const detail::SemaSession& sess = *impl_->session;
    const detail::SemaOut& out = sess.Out();
    const detail::DiagSink& sink = impl_->sink;
    for (size_t i = 0; i < out.funcs.size(); ++i) d.functions.push_back(DescribeScriptFunction(sess, sink, static_cast<int32_t>(i)));
    for (const auto& nf : impl_->registry->natives) d.functions.push_back(FromNative(nf));
    for (const auto& sd : sess.GetUnit().structs) {
        LsStruct st;
        st.name = sd->name;
        st.file = sink.FileName(sd->loc.source);
        st.line = sd->loc.line;
        const TypeId t = out.types.Find(sd->name);
        if (t != tid::Error)
            for (const auto& f : out.types.Get(t).fields) st.fields.push_back({f.name, out.types.Name(f.type), std::string()});
        d.structs.push_back(std::move(st));
    }
    for (const auto& ns : impl_->registry->structs) {
        LsStruct st;
        st.name = ns.name;
        st.native = true;
        for (const auto& f : ns.fields) st.fields.push_back({f.name, f.type, std::string()});
        d.structs.push_back(std::move(st));
    }
    for (const auto& ed : sess.GetUnit().enums) {
        LsEnum e;
        e.name = ed->name;
        e.flags = ed->flags;
        e.file = sink.FileName(ed->loc.source);
        e.line = ed->loc.line;
        const TypeId t = out.types.Find(ed->name);
        if (t != tid::Error) {
            const TypeDesc& td = out.types.Get(t);
            e.underlying = out.types.Name(td.underlying);
            e.values = td.enumerators;
        }
        d.enums.push_back(std::move(e));
    }
    for (const auto& ne : impl_->registry->enums) {
        LsEnum e;
        e.name = ne.name;
        e.underlying = ne.underlying;
        e.flags = ne.flags;
        e.native = true;
        e.values = ne.enumerators;
        d.enums.push_back(std::move(e));
    }
    for (const auto& g : out.globals) {
        LsGlobal lg;
        lg.name = g.name;
        lg.type = out.types.Name(g.type);
        lg.flags = g.flags;
        if (g.decl) { lg.file = sink.FileName(g.decl->loc.source); lg.line = g.decl->loc.line; }
        d.globals.push_back(std::move(lg));
    }
    return d;
}

LsMembers LanguageService::MembersOf(const std::string& handleType) const {
    LsMembers m;
    const detail::SemaOut& out = impl_->session->Out();
    std::string canon, err;
    if (!impl_->session->Canonical(handleType, canon, err)) return m;
    TypeId t = out.types.Find(canon);
    if (t == tid::Error || out.types.Get(t).kind != TypeKind::Handle) return m;
    std::set<std::string> seen, groups;
    for (TypeId level = t; level != tid::Error && m.bases.size() < 64; level = out.types.Get(level).base) {
        const std::string levelName = out.types.Name(level);
        if (level != t) m.bases.push_back(levelName);
        const std::string prefix = levelName + ".";
        for (const NativeFunction& nf : impl_->registry->natives) {
            if (nf.name.compare(0, prefix.size(), prefix) != 0) continue;
            LsMember mem;
            mem.name = nf.name.substr(prefix.size());
            mem.declaredIn = levelName;
            mem.function = FromNative(nf);
            const size_t dot = mem.name.find('.');
            if (dot != std::string::npos && groups.insert(mem.name.substr(0, dot)).second) m.groups.push_back(mem.name.substr(0, dot));
            // a member of a base type is hidden by a derived member of the same name and parameter list
            std::string key = mem.name + "(";
            for (size_t i = 1; i < nf.paramTypes.size(); ++i) key += nf.paramTypes[i] + ",";
            if (!seen.insert(key).second) continue;
            m.members.push_back(std::move(mem));
        }
    }
    return m;
}

std::unique_ptr<LanguageService> Engine::CreateLanguageService(const SourceFile& prelude, const CompileOptions& options) {
    std::unique_ptr<LanguageService> svc(new LanguageService());
    LanguageService::Impl& im = *svc->impl_;
    im.registry = &registry_;
    im.sink.AddFile("<unknown>");   // source id 0 is reserved for location-less diagnostics

    detail::PPConfig cfg;
    cfg.defines = options.defines;
    cfg.defines.emplace_back(options.debug ? "SCRIPT_DEBUG" : "SCRIPT_RELEASE", "1");
    cfg.resolver = options.resolver;
    cfg.builtinLibs = &builtinLibs_;
    cfg.maxIncludeDepth = options.maxIncludeDepth;
    cfg.maxMacroDepth = options.maxMacroDepth;
    cfg.maxTokens = options.maxExpandedTokens;

    detail::Unit unit;
    bool ok = detail::Preprocess(prelude, cfg, im.sink, im.pp);
    if (ok) ok = detail::Parse(im.pp.tokens, im.sink, unit);
    im.session.reset(new detail::SemaSession(std::move(unit), registry_, im.sink));   // analysed even after errors, for best-effort answers
    im.ok = ok && im.session->Ok();
    im.diags = im.sink.diags;
    return svc;
}

std::vector<std::string> Engine::ValidateRegistry() {
    std::vector<std::string> problems;
    SourceFile empty;
    empty.path = "<registry-check>";
    empty.text = "";
    MemoryIncludeResolver none;
    CompileOptions opt;
    opt.resolver = &none;
    std::unique_ptr<LanguageService> svc = CreateLanguageService(empty, opt);
    if (!svc->Ok()) {
        for (const Diagnostic& d : svc->Diagnostics()) if (d.severity == Severity::Error) problems.push_back("registry: " + d.message);
        return problems;   // the registry does not even set up; per-native checks would only repeat this
    }
    // Natives left out of every lookup because a type is not registered: one message each, naming the native.
    std::set<std::string> excluded;
    for (const auto& ex : svc->ExcludedNatives()) { problems.push_back(ex.second); excluded.insert(ex.first); }
    // The handle type a method native belongs to: the longest registered handle name followed by '.'.
    auto receiverOf = [this](const std::string& name, std::string& rest) {
        std::string best;
        for (const auto& h : registry_.handles) {
            const std::string& hn = h.name;
            if (hn.size() > best.size() && name.size() > hn.size() && name.compare(0, hn.size(), hn) == 0 && name[hn.size()] == '.') best = hn;
        }
        if (!best.empty()) rest = name.substr(best.size() + 1);
        return best;
    };
    for (size_t ni = builtin_.natives; ni < registry_.natives.size(); ++ni) {
        const NativeFunction& nf = registry_.natives[ni];
        if (excluded.count(nf.name)) continue;   // already reported above
        const std::string who = "native '" + nf.name + "': ";
        const size_t np = nf.paramTypes.size();
        std::string rest;
        const std::string recv = receiverOf(nf.name, rest);
        const size_t implicitSelf = recv.empty() ? 0 : 1;   // a method's receiver is implicit in the name list
        if (nf.declaredNames > nf.acceptedNames)   // registration drops the surplus names; say so
            problems.push_back(who + std::to_string(nf.declaredNames) + " parameter names for " + std::to_string(nf.acceptedNames) + " parameters");
        bool listOk = true;
        std::set<std::string> seen;
        for (const std::string& n : nf.paramNames) {
            if (n.empty()) continue;
            if (!seen.insert(n).second) problems.push_back(who + "duplicate parameter name '" + n + "'");
        }
        bool sawDefault = false;
        size_t firstDefault = nf.paramTypes.size();
        for (size_t i = 0; i < nf.paramDefaults.size() && i < np; ++i) {
            const std::string& d = nf.paramDefaults[i];
            if (d.empty()) {
                if (sawDefault) { problems.push_back(who + "required parameter #" + std::to_string(i + 1) + " follows a parameter with a default"); listOk = false; break; }
                continue;
            }
            if (!sawDefault) firstDefault = i;
            sawDefault = true;
            detail::DiagSink tmp;
            detail::ExprP ex = detail::ParseExpressionText(d, tmp);
            if (!ex || tmp.HasErrors()) { problems.push_back(who + "the default value '" + d + "' of parameter #" + std::to_string(i + 1) + " is not a valid expression"); listOk = false; }
        }
        // Resolve a call that passes only the required parameters: that builds (and type-checks) every default.
        bool hasCallback = false;
        for (const std::string& t : nf.paramTypes) if (t.rfind("callback<", 0) == 0) hasCallback = true;
        if (!listOk || hasCallback || (nf.async && !nf.async->start && !nf.thunk)) continue;
        const size_t required = std::min(firstDefault, np);
        std::vector<std::string> args(nf.paramTypes.begin() + static_cast<std::ptrdiff_t>(implicitSelf < required ? implicitSelf : required),
                                      nf.paramTypes.begin() + static_cast<std::ptrdiff_t>(required));
        LsCall call;
        const bool ok = recv.empty() ? svc->ResolveCall(nf.name, args, call) : svc->ResolveMethod(recv, rest, args, call);
        if (!ok) problems.push_back(who + (call.error.empty() ? std::string("the signature does not resolve") : call.error));
    }
    return problems;
}

}  // namespace rscript
