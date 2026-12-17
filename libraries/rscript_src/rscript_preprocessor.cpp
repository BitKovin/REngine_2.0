// rscript_preprocessor.cpp - token-based preprocessor (spec section 6).
//
// Supported: #include "x" / <x>, #pragma once, #pragma vectorize|novectorize, #define / #undef (object-like
// and function-like), #if / #ifdef / #ifndef / #elif / #else / #endif with defined(), #error, #warning.
// Not supported (diagnosed): '#' stringification and '##' pasting inside macro bodies, variadic macros.
// Macro expansion works on tokens (never raw text) and records an expansion trace for diagnostics.
#ifndef RSCRIPT_INTERNAL
#define RSCRIPT_INTERNAL
#endif
#include "../rscript.h"

namespace rscript {
namespace detail {

namespace {

struct Macro {
    std::string name;
    bool funcLike = false;
    std::vector<std::string> params;
    std::vector<Token> body;
    SourceLoc defLoc;
};

bool SameBody(const Macro& a, const Macro& b) {
    if (a.funcLike != b.funcLike || a.params != b.params || a.body.size() != b.body.size()) return false;
    for (size_t i = 0; i < a.body.size(); ++i) {
        if (a.body[i].kind != b.body[i].kind || a.body[i].text != b.body[i].text || a.body[i].ival != b.body[i].ival)
            return false;
    }
    return true;
}

struct Cond {
    bool active = false;
    bool taken = false;
    bool sawElse = false;
    bool parentActive = false;
    SourceLoc loc;
};

class Preprocessor {
public:
    Preprocessor(const PPConfig& cfg, DiagSink& sink, PPResult& out) : cfg_(cfg), sink_(sink), out_(out) {}

    bool Run(const SourceFile& root) {
        uint32_t startErrors = sink_.errors;
        DefinePredefined();
        ProcessFile(root, 0, SourceLoc());
        Token eof;
        eof.kind = Tok::Eof;
        eof.bol = true;
        if (!out_.tokens.empty()) eof.loc = out_.tokens.back().loc;
        out_.tokens.push_back(eof);
        return sink_.errors == startErrors;
    }

private:
    const PPConfig& cfg_;
    DiagSink& sink_;
    PPResult& out_;
    std::unordered_map<std::string, Macro> macros_;
    std::unordered_map<std::string, uint32_t> fileIds_;
    std::set<std::string> onceFiles_;
    std::vector<std::string> includeStack_;
    std::set<std::string> seenDeps_;
    uint64_t produced_ = 0;
    bool limitReported_ = false;

    uint32_t FileId(const std::string& path) {
        auto it = fileIds_.find(path);
        if (it != fileIds_.end()) return it->second;
        uint32_t id = sink_.AddFile(path);
        fileIds_[path] = id;
        return id;
    }

    void DefinePredefined() {
        uint32_t fid = sink_.AddFile("<predefined>");
        for (const auto& kv : cfg_.defines) {
            std::vector<Token> toks;
            std::string value = kv.second.empty() ? std::string("1") : kv.second;
            Lex(fid, value, sink_, toks);
            if (!toks.empty() && toks.back().kind == Tok::Eof) toks.pop_back();
            Macro m;
            m.name = kv.first;
            m.body = std::move(toks);
            for (auto& t : m.body) t.bol = false;
            m.defLoc.source = fid;
            macros_[m.name] = std::move(m);
        }
    }

    bool TokenBudget() {
        if (produced_ > cfg_.maxTokens) {
            if (!limitReported_) {
                limitReported_ = true;
                sink_.Error(DiagCode::MacroTokenLimit, SourceLoc(), "preprocessed output exceeds the token limit");
            }
            return false;
        }
        return true;
    }

    // ---- file processing -----------------------------------------------------
    void ProcessFile(const SourceFile& file, uint32_t depth, const SourceLoc& includeLoc) {
        (void)includeLoc;
        if (onceFiles_.count(file.path)) return;
        for (const auto& p : includeStack_) {
            if (p == file.path) {
                sink_.Error(DiagCode::IncludeCycle, includeLoc, "include cycle: '" + file.path + "' includes itself");
                return;
            }
        }
        if (!file.path.empty() && file.path[0] != '<' && seenDeps_.insert(file.path).second) {
            Dependency d;
            d.path = file.path;
            d.hash = HashString(file.text);
            out_.deps.push_back(std::move(d));
        }
        uint32_t fid = FileId(file.path);
        std::vector<Token> toks;
        Lex(fid, file.text, sink_, toks);
        includeStack_.push_back(file.path);

        std::vector<Cond> conds;
        std::vector<Token> pending;
        auto active = [&]() { return conds.empty() || conds.back().active; };
        auto flush = [&]() {
            if (pending.empty()) return;
            std::vector<std::string> act;
            std::vector<Token> expanded;
            ExpandRange(pending, expanded, act, 0);
            for (auto& t : expanded) {
                produced_++;
                if (!TokenBudget()) break;
                out_.tokens.push_back(std::move(t));
            }
            pending.clear();
        };

        size_t i = 0, n = toks.size();
        while (i < n && toks[i].kind != Tok::Eof) {
            const Token& t = toks[i];
            if (t.kind == Tok::Hash && t.bol) {
                flush();
                size_t j = i + 1;
                while (j < n && !toks[j].bol) ++j;
                std::vector<Token> line(toks.begin() + static_cast<std::ptrdiff_t>(i) + 1, toks.begin() + static_cast<std::ptrdiff_t>(j));
                Directive(t, line, file, depth, conds);
                i = j;
                continue;
            }
            if (active()) pending.push_back(t);
            ++i;
        }
        flush();
        for (const auto& c : conds)
            sink_.Error(DiagCode::UnterminatedConditional, c.loc, "unterminated conditional directive (missing #endif)");
        includeStack_.pop_back();
    }

    // ---- directives ------------------------------------------------------------
    void Directive(const Token& hash, std::vector<Token>& line, const SourceFile& file, uint32_t depth,
                   std::vector<Cond>& conds) {
        if (line.empty()) return;   // null directive
        const std::string name = line[0].text;
        bool active = conds.empty() || conds.back().active;
        std::vector<Token> rest(line.begin() + 1, line.end());

        if (name == "if" || name == "ifdef" || name == "ifndef") {
            Cond c;
            c.loc = hash.loc;
            c.parentActive = active;
            if (!active) { c.active = false; c.taken = true; }
            else {
                bool v = false;
                if (name == "if") v = EvalCondition(rest, hash.loc);
                else {
                    if (rest.empty() || rest[0].kind != Tok::Ident) {
                        sink_.Error(DiagCode::InvalidDirective, hash.loc, "#" + name + " requires a macro name");
                    } else {
                        bool def = macros_.count(rest[0].text) != 0;
                        v = (name == "ifdef") ? def : !def;
                    }
                }
                c.active = v;
                c.taken = v;
            }
            conds.push_back(c);
            return;
        }
        if (name == "elif") {
            if (conds.empty()) { sink_.Error(DiagCode::UnmatchedDirective, hash.loc, "#elif without #if"); return; }
            Cond& c = conds.back();
            if (c.sawElse) { sink_.Error(DiagCode::UnmatchedDirective, hash.loc, "#elif after #else"); return; }
            if (!c.parentActive || c.taken) { c.active = false; return; }
            bool v = EvalCondition(rest, hash.loc);
            c.active = v;
            c.taken = v;
            return;
        }
        if (name == "else") {
            if (conds.empty()) { sink_.Error(DiagCode::UnmatchedDirective, hash.loc, "#else without #if"); return; }
            Cond& c = conds.back();
            if (c.sawElse) { sink_.Error(DiagCode::UnmatchedDirective, hash.loc, "duplicate #else"); return; }
            c.sawElse = true;
            c.active = c.parentActive && !c.taken;
            c.taken = true;
            return;
        }
        if (name == "endif") {
            if (conds.empty()) { sink_.Error(DiagCode::UnmatchedDirective, hash.loc, "#endif without #if"); return; }
            conds.pop_back();
            return;
        }
        if (!active) return;

        if (name == "define") { Define(hash, rest); return; }
        if (name == "undef") {
            if (rest.empty() || rest[0].kind != Tok::Ident) sink_.Error(DiagCode::InvalidDirective, hash.loc, "#undef requires a macro name");
            else macros_.erase(rest[0].text);
            return;
        }
        if (name == "include") { Include(hash, rest, file, depth); return; }
        if (name == "error" || name == "warning") {
            std::string msg;
            for (const auto& t : rest) {
                if (!msg.empty() && t.space) msg += " ";
                msg += TokenText(t);
            }
            if (name == "error") sink_.Error(DiagCode::UserError, hash.loc, "#error " + msg);
            else sink_.Warning(DiagCode::UserWarning, hash.loc, "#warning " + msg);
            return;
        }
        if (name == "pragma") { Pragma(hash, rest, file); return; }
        sink_.Error(DiagCode::InvalidDirective, hash.loc, "unknown preprocessor directive '#" + name + "'");
    }

    static std::string TokenText(const Token& t) {
        if (t.kind == Tok::Ident || t.kind == Tok::IntLit || t.kind == Tok::FloatLit) return t.text;
        if (t.kind == Tok::StringLit) return "\"" + t.text + "\"";
        return TokName(t.kind);
    }

    void Pragma(const Token& hash, std::vector<Token>& rest, const SourceFile& file) {
        if (rest.empty()) { sink_.Warning(DiagCode::UnknownPragma, hash.loc, "empty #pragma ignored"); return; }
        const std::string& p = rest[0].text;
        if (p == "once") { onceFiles_.insert(file.path); return; }
        if (p == "vectorize" || p == "novectorize") {
            Token t;
            t.kind = Tok::Pragma;
            t.loc = hash.loc;
            t.text = p;
            produced_++;
            out_.tokens.push_back(std::move(t));
            return;
        }
        sink_.Warning(DiagCode::UnknownPragma, hash.loc, "unknown #pragma '" + p + "' ignored");
    }

    void Define(const Token& hash, std::vector<Token>& rest) {
        if (rest.empty() || rest[0].kind != Tok::Ident) {
            sink_.Error(DiagCode::InvalidDirective, hash.loc, "#define requires a macro name");
            return;
        }
        Macro m;
        m.name = rest[0].text;
        m.defLoc = rest[0].loc;
        size_t i = 1;
        if (i < rest.size() && rest[i].kind == Tok::LParen && !rest[i].space) {
            m.funcLike = true;
            ++i;
            bool ok = true;
            if (i < rest.size() && rest[i].kind == Tok::RParen) ++i;
            else {
                while (true) {
                    if (i >= rest.size() || rest[i].kind != Tok::Ident) { ok = false; break; }
                    m.params.push_back(rest[i].text);
                    ++i;
                    if (i < rest.size() && rest[i].kind == Tok::Comma) { ++i; continue; }
                    if (i < rest.size() && rest[i].kind == Tok::RParen) { ++i; break; }
                    ok = false;
                    break;
                }
            }
            if (!ok) { sink_.Error(DiagCode::InvalidDirective, hash.loc, "malformed macro parameter list"); return; }
        }
        for (; i < rest.size(); ++i) {
            if (rest[i].kind == Tok::Hash || rest[i].kind == Tok::HashHash) {
                sink_.Error(DiagCode::InvalidDirective, rest[i].loc,
                            "'#' and '##' are not supported in macro bodies; use a typed constant or function instead");
                return;
            }
            Token b = rest[i];
            b.bol = false;
            m.body.push_back(std::move(b));
        }
        auto it = macros_.find(m.name);
        if (it != macros_.end() && !SameBody(it->second, m)) {
            sink_.Warning(DiagCode::MacroRedefinition, hash.loc, "macro '" + m.name + "' redefined with a different body",
                          {"previous definition at " + sink_.FileName(it->second.defLoc.source) + ":" +
                           std::to_string(it->second.defLoc.line)});
        }
        macros_[m.name] = std::move(m);
    }

    void Include(const Token& hash, std::vector<Token>& rest, const SourceFile& file, uint32_t depth) {
        if (rest.empty() || rest[0].kind != Tok::StringLit) {
            sink_.Error(DiagCode::InvalidDirective, hash.loc, "#include expects \"file\" or <file>");
            return;
        }
        if (depth + 1 > cfg_.maxIncludeDepth) {
            sink_.Error(DiagCode::IncludeDepthExceeded, hash.loc, "include depth limit exceeded");
            return;
        }
        IncludeRequest req;
        req.name = rest[0].text;
        req.angled = (rest[0].litFlags & kLitAngled) != 0;
        req.includingPath = file.path;
        SourceFile found;
        std::vector<std::string> attempted;
        bool ok = false;
        if (cfg_.resolver) ok = cfg_.resolver->Resolve(req, found, attempted);
        if (ok) {   // recorded for Native AOT: the requests and what they resolved to (the same request is listed once)
            bool known = false;
            for (const IncludeRecord& r : out_.includes)
                if (r.request.name == req.name && r.request.angled == req.angled && r.request.includingPath == req.includingPath) { known = true; break; }
            if (!known) {
                IncludeRecord rec;
                rec.request = req;
                rec.resolvedPath = found.path;
                rec.hash = HashString(found.text);
                out_.includes.push_back(std::move(rec));
            }
        }
        if (!ok && cfg_.builtinLibs) {
            auto it = cfg_.builtinLibs->find(req.name);
            if (it != cfg_.builtinLibs->end()) {
                found.path = "<builtin>/" + req.name;
                found.text = it->second;
                ok = true;
            }
        }
        if (!ok) {
            std::vector<std::string> notes;
            for (const auto& a : attempted) notes.push_back("tried: " + a);
            if (!cfg_.resolver) notes.push_back("no include resolver was provided");
            sink_.Error(DiagCode::IncludeNotFound, hash.loc, "cannot open include '" + req.name + "'", notes);
            return;
        }
        ProcessFile(found, depth + 1, hash.loc);
    }

    // ---- macro expansion -------------------------------------------------------
    static bool IsActive(const std::vector<std::string>& active, const std::string& n) {
        for (const auto& a : active) if (a == n) return true;
        return false;
    }

    uint32_t NewExpansion(const Macro& m, const Token& use) {
        ExpansionRecord r;
        r.macro = m.name;
        r.defLoc = m.defLoc;
        r.useLoc = use.loc;
        r.parent = use.loc.expansion;
        sink_.expansions.push_back(std::move(r));
        return static_cast<uint32_t>(sink_.expansions.size() - 1);
    }

    void ExpandRange(const std::vector<Token>& in, std::vector<Token>& out, std::vector<std::string>& active, uint32_t depth) {
        size_t i = 0;
        while (i < in.size()) {
            const Token& t = in[i];
            if (t.kind != Tok::Ident || limitReported_) { out.push_back(t); ++i; continue; }
            auto it = macros_.find(t.text);
            if (it == macros_.end() || IsActive(active, t.text)) { out.push_back(t); ++i; continue; }
            const Macro& m = it->second;
            if (depth >= cfg_.maxMacroDepth) {
                sink_.Error(DiagCode::MacroExpansionDepth, t.loc, "macro expansion depth limit exceeded while expanding '" + m.name + "'");
                limitReported_ = true;
                out.push_back(t);
                ++i;
                continue;
            }
            produced_ += m.body.size() + 1;
            if (!TokenBudget()) { out.push_back(t); ++i; continue; }
            if (!m.funcLike) {
                uint32_t exp = NewExpansion(m, t);
                std::vector<Token> body;
                body.reserve(m.body.size());
                for (const Token& b : m.body) {
                    Token c = b;
                    c.loc = t.loc;
                    c.loc.expansion = exp;
                    body.push_back(std::move(c));
                }
                if (!body.empty()) body[0].space = t.space;
                ++i;
                active.push_back(m.name);
                ExpandRange(body, out, active, depth + 1);
                active.pop_back();
                continue;
            }
            // function-like: needs '(' as the next token, otherwise it is an ordinary identifier
            if (i + 1 >= in.size() || in[i + 1].kind != Tok::LParen) { out.push_back(t); ++i; continue; }
            std::vector<std::vector<Token>> args(1);
            int paren = 0;
            size_t k = i + 2;
            bool closed = false;
            for (; k < in.size(); ++k) {
                const Token& a = in[k];
                if (a.kind == Tok::LParen) { ++paren; args.back().push_back(a); }
                else if (a.kind == Tok::RParen) {
                    if (paren == 0) { closed = true; break; }
                    --paren;
                    args.back().push_back(a);
                } else if (a.kind == Tok::Comma && paren == 0) args.emplace_back();
                else args.back().push_back(a);
            }
            if (!closed) {
                sink_.Error(DiagCode::UnterminatedMacroCall, t.loc, "unterminated argument list for macro '" + m.name + "'");
                out.push_back(t);
                ++i;
                continue;
            }
            i = k + 1;
            if (m.params.empty() && args.size() == 1 && args[0].empty()) args.clear();
            if (args.size() != m.params.size()) {
                sink_.Error(DiagCode::MacroArgumentCount, t.loc,
                            "macro '" + m.name + "' expects " + std::to_string(m.params.size()) + " argument(s) but " +
                                std::to_string(args.size()) + " were given");
                continue;
            }
            std::vector<std::vector<Token>> expandedArgs(args.size());
            for (size_t a = 0; a < args.size(); ++a) ExpandRange(args[a], expandedArgs[a], active, depth + 1);
            uint32_t exp = NewExpansion(m, t);
            std::vector<Token> body;
            for (const Token& b : m.body) {
                if (b.kind == Tok::Ident) {
                    size_t p = 0;
                    for (; p < m.params.size(); ++p) if (m.params[p] == b.text) break;
                    if (p < m.params.size()) {
                        size_t first = body.size();
                        for (const Token& at : expandedArgs[p]) body.push_back(at);
                        if (first < body.size()) body[first].space = b.space;
                        continue;
                    }
                }
                Token c = b;
                c.loc = t.loc;
                c.loc.expansion = exp;
                body.push_back(std::move(c));
            }
            active.push_back(m.name);
            ExpandRange(body, out, active, depth + 1);
            active.pop_back();
        }
    }

    // ---- #if expression evaluation ----------------------------------------------
    bool EvalCondition(std::vector<Token>& rest, const SourceLoc& loc) {
        if (rest.empty()) {
            sink_.Error(DiagCode::PreprocessorExpression, loc, "#if requires an expression");
            return false;
        }
        // replace defined X / defined(X) before macro expansion
        std::vector<Token> pre;
        for (size_t i = 0; i < rest.size(); ++i) {
            if (rest[i].kind == Tok::Ident && rest[i].text == "defined") {
                size_t j = i + 1;
                bool paren = false;
                if (j < rest.size() && rest[j].kind == Tok::LParen) { paren = true; ++j; }
                if (j >= rest.size() || rest[j].kind != Tok::Ident) {
                    sink_.Error(DiagCode::PreprocessorExpression, rest[i].loc, "'defined' requires a macro name");
                    return false;
                }
                bool def = macros_.count(rest[j].text) != 0;
                if (paren) {
                    ++j;
                    if (j >= rest.size() || rest[j].kind != Tok::RParen) {
                        sink_.Error(DiagCode::PreprocessorExpression, rest[i].loc, "missing ')' after defined(");
                        return false;
                    }
                }
                Token v;
                v.kind = Tok::IntLit;
                v.loc = rest[i].loc;
                v.ival = def ? 1 : 0;
                v.text = def ? "1" : "0";
                pre.push_back(v);
                i = j;
            } else pre.push_back(rest[i]);
        }
        std::vector<Token> expanded;
        std::vector<std::string> act;
        ExpandRange(pre, expanded, act, 0);
        ExprEval ev{expanded, 0, sink_, loc, true};
        int64_t v = ev.Ternary(true);
        if (ev.ok && ev.pos != expanded.size()) {
            sink_.Error(DiagCode::PreprocessorExpression, loc, "unexpected token in #if expression");
            return false;
        }
        return ev.ok && v != 0;
    }

    struct ExprEval {
        const std::vector<Token>& t;
        size_t pos;
        DiagSink& sink;
        SourceLoc loc;
        bool ok;

        void Fail(const std::string& msg) {
            if (ok) sink.Error(DiagCode::PreprocessorExpression, loc, msg);
            ok = false;
        }
        bool Is(Tok k) const { return pos < t.size() && t[pos].kind == k; }
        int64_t Primary(bool live) {
            if (pos >= t.size()) { Fail("unexpected end of #if expression"); return 0; }
            const Token& tk = t[pos];
            switch (tk.kind) {
                case Tok::IntLit: ++pos; return static_cast<int64_t>(tk.ival);
                case Tok::KwTrue: ++pos; return 1;
                case Tok::KwFalse: ++pos; return 0;
                case Tok::Ident: ++pos; return 0;   // undefined identifiers evaluate to 0 (documented)
                case Tok::LParen: {
                    ++pos;
                    int64_t v = Ternary(live);
                    if (!Is(Tok::RParen)) { Fail("missing ')' in #if expression"); return 0; }
                    ++pos;
                    return v;
                }
                case Tok::Bang: ++pos; return Primary(live) == 0 ? 1 : 0;
                case Tok::Tilde: ++pos; return ~Primary(live);
                case Tok::Minus: ++pos; return static_cast<int64_t>(0 - static_cast<uint64_t>(Primary(live)));
                case Tok::Plus: ++pos; return Primary(live);
                default: break;
            }
            Fail("invalid token in #if expression");
            return 0;
        }
        int Prec(Tok k) const {
            switch (k) {
                case Tok::Star: case Tok::Slash: case Tok::Percent: return 10;
                case Tok::Plus: case Tok::Minus: return 9;
                case Tok::Shl: case Tok::Shr: return 8;
                case Tok::Less: case Tok::LessEq: case Tok::Greater: case Tok::GreaterEq: return 7;
                case Tok::EqEq: case Tok::NotEq: return 6;
                case Tok::Amp: return 5;
                case Tok::Caret: return 4;
                case Tok::Pipe: return 3;
                case Tok::AndAnd: return 2;
                case Tok::OrOr: return 1;
                default: return 0;
            }
        }
        int64_t Binary(int minPrec, bool live) {
            int64_t lhs = Primary(live);
            while (ok && pos < t.size()) {
                Tok op = t[pos].kind;
                int p = Prec(op);
                if (p == 0 || p < minPrec) break;
                ++pos;
                bool rhsLive = live;
                if (op == Tok::AndAnd && lhs == 0) rhsLive = false;
                if (op == Tok::OrOr && lhs != 0) rhsLive = false;
                int64_t rhs = Binary(p + 1, rhsLive);
                uint64_t ul = static_cast<uint64_t>(lhs), ur = static_cast<uint64_t>(rhs);
                switch (op) {
                    case Tok::Star: lhs = static_cast<int64_t>(ul * ur); break;
                    case Tok::Slash:
                    case Tok::Percent:
                        if (rhs == 0) { if (live) Fail("division by zero in #if expression"); lhs = 0; }
                        else if (lhs == std::numeric_limits<int64_t>::min() && rhs == -1) lhs = op == Tok::Slash ? lhs : 0;
                        else lhs = op == Tok::Slash ? lhs / rhs : lhs % rhs;
                        break;
                    case Tok::Plus: lhs = static_cast<int64_t>(ul + ur); break;
                    case Tok::Minus: lhs = static_cast<int64_t>(ul - ur); break;
                    case Tok::Shl: lhs = (rhs < 0 || rhs > 63) ? 0 : static_cast<int64_t>(ul << rhs); break;
                    case Tok::Shr: lhs = (rhs < 0 || rhs > 63) ? (lhs < 0 ? -1 : 0) : (lhs >> rhs); break;
                    case Tok::Less: lhs = lhs < rhs; break;
                    case Tok::LessEq: lhs = lhs <= rhs; break;
                    case Tok::Greater: lhs = lhs > rhs; break;
                    case Tok::GreaterEq: lhs = lhs >= rhs; break;
                    case Tok::EqEq: lhs = lhs == rhs; break;
                    case Tok::NotEq: lhs = lhs != rhs; break;
                    case Tok::Amp: lhs = lhs & rhs; break;
                    case Tok::Caret: lhs = lhs ^ rhs; break;
                    case Tok::Pipe: lhs = lhs | rhs; break;
                    case Tok::AndAnd: lhs = (lhs != 0 && rhs != 0); break;
                    case Tok::OrOr: lhs = (lhs != 0 || rhs != 0); break;
                    default: break;
                }
            }
            return lhs;
        }
        int64_t Ternary(bool live) {
            int64_t c = Binary(1, live);
            if (ok && Is(Tok::Question)) {
                ++pos;
                int64_t a = Ternary(live && c != 0);
                if (!Is(Tok::Colon)) { Fail("missing ':' in #if expression"); return 0; }
                ++pos;
                int64_t b = Ternary(live && c == 0);
                return c != 0 ? a : b;
            }
            return c;
        }
    };
};

}  // namespace

bool Preprocess(const SourceFile& root, const PPConfig& config, DiagSink& sink, PPResult& out) {
    Preprocessor pp(config, sink, out);
    return pp.Run(root);
}

}  // namespace detail
}  // namespace rscript
