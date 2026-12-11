// rscript_parser.cpp - recursive-descent parser producing the AST (spec section 3 / plan phase 5).
#ifndef RSCRIPT_INTERNAL
#define RSCRIPT_INTERNAL
#endif
#include "../rscript.h"

namespace rscript {
namespace detail {

namespace {

bool IsPrimitiveTypeTok(Tok k) {
    switch (k) {
        case Tok::KwVoid: case Tok::KwBool: case Tok::KwInt8: case Tok::KwInt16: case Tok::KwInt32:
        case Tok::KwInt64: case Tok::KwUInt8: case Tok::KwUInt16: case Tok::KwUInt32: case Tok::KwUInt64:
        case Tok::KwFloat: case Tok::KwDouble: case Tok::KwString:
            return true;
        default:
            return false;
    }
}

bool IsAssignOp(Tok k) {
    switch (k) {
        case Tok::Assign: case Tok::PlusAssign: case Tok::MinusAssign: case Tok::StarAssign:
        case Tok::SlashAssign: case Tok::PercentAssign: case Tok::AmpAssign: case Tok::PipeAssign:
        case Tok::CaretAssign: case Tok::ShlAssign: case Tok::ShrAssign:
            return true;
        default:
            return false;
    }
}

int BinaryPrec(Tok k) {
    switch (k) {
        case Tok::Star: case Tok::Slash: case Tok::Percent: return 11;
        case Tok::Plus: case Tok::Minus: return 10;
        case Tok::Shl: case Tok::Shr: return 9;
        case Tok::Less: case Tok::LessEq: case Tok::Greater: case Tok::GreaterEq: return 8;
        case Tok::EqEq: case Tok::NotEq: return 7;
        case Tok::Amp: return 6;
        case Tok::Caret: return 5;
        case Tok::Pipe: return 4;
        case Tok::AndAnd: return 3;
        case Tok::OrOr: return 2;
        default: return 0;
    }
}

class Parser {
public:
    Parser(std::vector<Token>& toks, DiagSink& sink, Unit& unit) : t_(toks), sink_(sink), unit_(unit) {
        if (t_.empty() || t_.back().kind != Tok::Eof) {
            Token eof;
            eof.kind = Tok::Eof;
            if (!t_.empty()) eof.loc = t_.back().loc;
            t_.push_back(eof);
        }
    }

    // A single expression (the default value of a native parameter, written in the registry as script text); null after an error.
    ExprP ParseSingleExpression() {
        ExprP e = ParseExpr();
        if (!panic_ && Cur().kind != Tok::Eof) Error(DiagCode::UnexpectedToken, Cur().loc, "unexpected " + Describe(Cur()) + " after the expression");
        return panic_ ? nullptr : std::move(e);
    }

    // A single type (language service); false after an error.
    bool ParseTypeOnly(TypeSyntax& out) {
        out = ParseType();
        if (!panic_ && Cur().kind != Tok::Eof) Error(DiagCode::UnexpectedToken, Cur().loc, "unexpected " + Describe(Cur()) + " after the type");
        return !panic_ && out.valid;
    }

    void ParseUnit() {
        while (Cur().kind != Tok::Eof) {
            size_t before = pos_;
            ParseTopLevel();
            if (pos_ == before) Advance();   // guarantee progress
        }
    }

private:
    std::vector<Token>& t_;
    DiagSink& sink_;
    Unit& unit_;
    size_t pos_ = 0;
    bool panic_ = false;
    uint8_t pendingPragma_ = 0;

    // ---- token helpers --------------------------------------------------------
    const Token& Cur() const { return t_[pos_]; }
    const Token& PeekTok(size_t k = 1) const { return t_[std::min(pos_ + k, t_.size() - 1)]; }
    Tok Kind() const { return Cur().kind; }
    void Advance() { if (pos_ + 1 < t_.size()) ++pos_; }
    bool Accept(Tok k) { if (Kind() == k) { Advance(); return true; } return false; }

    // A name was expected after a type. `int32[3] a` / `int32[3] F()` is the one mistake worth a hint of its own:
    // fixed-size arrays are written `T name[N]` and are not a type a function can return.
    void ExpectedName(const char* what, bool function) {
        if (Kind() == Tok::LBracket) {
            Error(DiagCode::UnexpectedToken, Cur().loc, std::string("expected ") + what + " but found '['; a fixed-size array is declared 'T name[N]'" +
                  (function ? " (a function cannot return one: return a dynamic array 'T[]')" : ""));
            return;
        }
        Error(DiagCode::UnexpectedToken, Cur().loc, std::string("expected ") + what + " but found " + Describe(Cur()));
    }

    void Error(DiagCode code, const SourceLoc& loc, const std::string& msg) {
        if (panic_) return;
        panic_ = true;
        sink_.Error(code, loc, msg);
    }
    bool Expect(Tok k, const char* what) {
        if (Kind() == k) { Advance(); return true; }
        Error(DiagCode::UnexpectedToken, Cur().loc,
              std::string("expected ") + what + " but found " + Describe(Cur()));
        return false;
    }
    static std::string Describe(const Token& t) {
        if (t.kind == Tok::Ident) return "identifier '" + t.text + "'";
        if (t.kind == Tok::IntLit || t.kind == Tok::FloatLit) return "literal " + t.text;
        return std::string("'") + TokName(t.kind) + "'";
    }
    // Skip to the end of the current statement/declaration.
    void Sync() {
        int depth = 0;
        while (Kind() != Tok::Eof) {
            Tok k = Kind();
            if (k == Tok::LBrace) ++depth;
            else if (k == Tok::RBrace) {
                if (depth == 0) break;
                --depth;
                if (depth == 0) { Advance(); break; }
            } else if (k == Tok::Semi && depth == 0) { Advance(); break; }
            Advance();
        }
        panic_ = false;
    }
    void Unsupported(const SourceLoc& loc, const std::string& what) {
        sink_.Error(DiagCode::NotYetSupported, loc, what + " is not supported yet in this version of rscript");
    }

    // ---- types --------------------------------------------------------------------
    bool StartsType() const {
        Tok k = Kind();
        return IsPrimitiveTypeTok(k) || k == Tok::KwConst || k == Tok::Ident || k == Tok::LParen;
    }

    // ---- token lookahead used to tell tuple types / unpacking from parenthesised expressions ------------
    // Skips one type starting at token index p (primitive or identifier, optional <...>, nested tuple, [] and &).
    bool ScanType(size_t& p) const {
        auto K = [&](size_t i) { return t_[std::min(i, t_.size() - 1)].kind; };
        if (K(p) == Tok::KwConst) ++p;
        if (K(p) == Tok::LParen) {
            ++p;
            while (true) {
                if (!ScanType(p)) return false;
                if (K(p) == Tok::Comma) { ++p; continue; }
                if (K(p) == Tok::RParen) { ++p; break; }
                return false;
            }
        } else if (IsPrimitiveTypeTok(K(p)) || K(p) == Tok::Ident) {
            ++p;
            if (K(p) == Tok::Less) {
                int depth = 0;
                while (true) {
                    Tok k = K(p);
                    if (k == Tok::Less) ++depth;
                    else if (k == Tok::Greater) --depth;
                    else if (k == Tok::Shr) depth -= 2;
                    else if (k == Tok::Eof || k == Tok::Semi || k == Tok::LBrace) return false;
                    ++p;
                    if (depth <= 0) break;
                }
            }
        } else return false;
        while (K(p) == Tok::LBracket && K(p + 1) == Tok::RBracket) p += 2;
        if (K(p) == Tok::Amp) ++p;
        return true;
    }

    // At `(`: 0 = ordinary expression, 1 = declaration of a tuple-typed variable, 2 = unpacking declaration.
    int ClassifyParenStatement() const {
        auto K = [&](size_t i) { return t_[std::min(i, t_.size() - 1)].kind; };
        size_t p = pos_ + 1;
        int count = 0, named = 0;
        while (true) {
            if (!ScanType(p)) return 0;
            ++count;
            if (K(p) == Tok::Ident) { ++named; ++p; }
            if (K(p) == Tok::Comma) { ++p; continue; }
            if (K(p) == Tok::RParen) { ++p; break; }
            return 0;
        }
        if (count >= 2 && named == count && K(p) == Tok::Assign) return 2;
        if (named == 0 && (K(p) == Tok::Ident || (K(p) == Tok::LBracket && K(p + 1) == Tok::RBracket) || K(p) == Tok::Amp)) return 1;
        return 0;
    }

    // After `for (`: `T x :` or `I i, T x :` (each declarator may carry fixed dimensions `x[3]`) starts a range-based loop;
    // anything else (`T x = ...;`, `x = ...;`, `;`) is the classic three-part form. Pure lookahead, reports nothing.
    bool IsForEachHead() const {
        auto K = [&](size_t i) { return t_[std::min(i, t_.size() - 1)].kind; };
        size_t p = pos_;
        for (int declarator = 0; declarator < 2; ++declarator) {
            if (!ScanType(p) || K(p) != Tok::Ident) return false;
            ++p;
            while (K(p) == Tok::LBracket && K(p + 1) == Tok::IntLit && K(p + 2) == Tok::RBracket) p += 3;
            if (K(p) == Tok::Colon) return true;
            if (K(p) != Tok::Comma) return false;
            ++p;
        }
        return false;
    }

    // `T x : seq) body` or `I i, T x : seq) body` after the already consumed `for (`.
    StmtP ParseForEach(StmtP s) {
        s->kind = SK::ForEach;
        auto declarator = [&](TypeSyntax& type, std::string& name, SourceLoc& nameLoc) {
            type = ParseType();
            if (panic_) return false;
            if (Kind() != Tok::Ident) { ExpectedName("a variable name", false); return false; }
            name = Cur().text;
            nameLoc = Cur().loc;
            Advance();
            ParseArrayDims(type);
            return !panic_;
        };
        if (!declarator(s->declType, s->name, s->nameLoc)) return s;
        if (Accept(Tok::Comma)) {   // the first declarator was the index
            s->hasIndex = true;
            s->idxType = std::move(s->declType);
            s->idxName = std::move(s->name);
            s->idxLoc = s->nameLoc;
            if (!declarator(s->declType, s->name, s->nameLoc)) return s;
        }
        if (!Expect(Tok::Colon, "':'")) return s;
        s->expr = ParseExpr();
        if (!panic_ && Kind() == Tok::DotDot) { Advance(); s->rangeHi = ParseExpr(); }   // integer range `lo..hi`
        Expect(Tok::RParen, "')'");
        s->thenS = ParseStatement();
        return s;
    }

    TypeSyntax ParseType() {
        TypeSyntax ts;
        ts.loc = Cur().loc;
        if (Accept(Tok::KwConst)) ts.isConst = true;
        if (Kind() == Tok::LParen) {
            Advance();
            ts.name = "$tuple";
            ts.args.push_back(ParseType());
            while (Accept(Tok::Comma)) ts.args.push_back(ParseType());
            if (!Expect(Tok::RParen, "')'")) return ts;
            if (ts.args.size() < 2) { Error(DiagCode::SyntaxError, ts.loc, "a tuple type needs at least two elements"); return ts; }
        } else if (IsPrimitiveTypeTok(Kind())) {
            ts.name = Cur().text;
            Advance();
        } else if (Kind() == Tok::Ident) {
            ts.name = Cur().text;
            Advance();
            if (Kind() == Tok::Less) {
                Advance();
                ts.args.push_back(ParseType());
                while (Accept(Tok::Comma)) ts.args.push_back(ParseType());
                if (Kind() == Tok::Shr) t_[pos_].kind = Tok::Greater;   // split '>>'
                else Expect(Tok::Greater, "'>'");
            }
        } else {
            Error(DiagCode::UnexpectedToken, Cur().loc, "expected a type but found " + Describe(Cur()));
            return ts;
        }
        if (Kind() == Tok::Amp) { ts.isRef = true; Advance(); }
        if (Kind() == Tok::LBracket && PeekTok().kind == Tok::RBracket) {
            ts.isDynArray = true; Advance(); Advance();
            if (ts.isRef) Error(DiagCode::SyntaxError, ts.loc, "write a reference to an array as 'T[]&'");
            if (Kind() == Tok::Amp) { ts.isRef = true; Advance(); }
        }
        ts.valid = true;
        return ts;
    }

    // Fixed-size array dimensions after a declarator name: `name[16]`, `name[4][4]`, `name[kCount * 2]`. A size is an integer literal or a
    // constant expression (DesignAdditions AH); the checker evaluates the latter.
    void ParseArrayDims(TypeSyntax& ts) {
        while (Kind() == Tok::LBracket) {
            SourceLoc loc = Cur().loc;
            Advance();
            if (Kind() == Tok::RBracket) {
                Error(DiagCode::SyntaxError, Cur().loc, "array size must be an integer constant but found ']'");
                return;
            }
            if (Kind() == Tok::IntLit && PeekTok().kind == Tok::RBracket) {
                ts.dims.push_back(Cur().ival);
                ts.dimLocs.push_back(loc);
                ts.dimExprs.push_back(nullptr);
                Advance();
            } else {
                ExprP e = ParseTernary();
                ts.dims.push_back(0);
                ts.dimLocs.push_back(loc);
                ts.dimExprs.push_back(std::shared_ptr<Expr>(std::move(e)));
            }
            if (!Expect(Tok::RBracket, "']'")) return;
        }
    }

    bool IsDeclStart() const {
        Tok k = Kind();
        if (k == Tok::KwConst) return true;
        if (IsPrimitiveTypeTok(k)) {
            Tok n = PeekTok().kind;
            return n == Tok::Ident || n == Tok::Amp || n == Tok::LBracket;
        }
        if (k == Tok::Ident) {
            if ((Cur().text == "Task" || Cur().text == "Option" || Cur().text == "Result" || Cur().text == "RaceResult" || Cur().text == "Span" || Cur().text == "ReadOnlySpan" || Cur().text == "Map") && PeekTok().kind == Tok::Less) return true;
            if (PeekTok().kind == Tok::LBracket && PeekTok(2).kind == Tok::RBracket) return true;   // Name[] var
            if (PeekTok().kind == Tok::Less) {   // `Entity<Door> d`, `Entity<Door>[] ds`: a family handle type followed by a variable name
                size_t p = pos_;
                if (ScanType(p)) { const Tok n = t_[std::min(p, t_.size() - 1)].kind; if (n == Tok::Ident || n == Tok::Amp) return true; }
                return false;
            }
            return PeekTok().kind == Tok::Ident;
        }
        return false;
    }

    // ---- expressions ------------------------------------------------------------------
    ExprP Make(EK kind, const SourceLoc& loc) {
        ExprP e = std::make_unique<Expr>();
        e->kind = kind;
        e->loc = loc;
        return e;
    }

    ExprP ParseExpr() { return ParseAssignment(); }

    ExprP ParseAssignment() {
        ExprP lhs = ParseTernary();
        if (IsAssignOp(Kind())) {
            ExprP e = Make(EK::Assign, Cur().loc);
            e->op = Kind();
            Advance();
            e->a = std::move(lhs);
            e->b = ParseAssignment();
            return e;
        }
        return lhs;
    }

    ExprP ParseTernary() {
        ExprP cond = ParseBinary(2);
        if (Kind() == Tok::Question) {
            ExprP e = Make(EK::Ternary, Cur().loc);
            Advance();
            e->a = std::move(cond);
            e->b = ParseAssignment();
            Expect(Tok::Colon, "':' in conditional expression");
            e->c = ParseTernary();
            return e;
        }
        return cond;
    }

    ExprP ParseBinary(int minPrec) {
        ExprP lhs = ParseUnary();
        while (true) {
            int p = BinaryPrec(Kind());
            if (p == 0 || p < minPrec) break;
            ExprP e = Make(EK::Binary, Cur().loc);
            e->op = Kind();
            Advance();
            e->a = std::move(lhs);
            e->b = ParseBinary(p + 1);
            lhs = std::move(e);
        }
        return lhs;
    }

    ExprP ParseUnary() {
        const Token& t = Cur();
        switch (t.kind) {
            case Tok::Plus: case Tok::Minus: case Tok::Bang: case Tok::Tilde: case Tok::PlusPlus: case Tok::MinusMinus: {
                ExprP e = Make(EK::Unary, t.loc);
                e->op = t.kind;
                Advance();
                e->a = ParseUnary();
                return e;
            }
            case Tok::KwSpawn: case Tok::KwAwait: {
                ExprP e = Make(t.kind == Tok::KwSpawn ? EK::Spawn : EK::Await, t.loc);
                Advance();
                e->a = ParseUnary();
                return e;
            }
            case Tok::LParen:
                // C-style cast to a primitive type: (float)x
                if (IsPrimitiveTypeTok(PeekTok().kind) && PeekTok(2).kind == Tok::RParen) {
                    ExprP e = Make(EK::Cast, t.loc);
                    Advance();
                    e->castType = ParseType();
                    Expect(Tok::RParen, "')'");
                    e->a = ParseUnary();
                    return e;
                }
                break;
            default: break;
        }
        return ParsePostfix();
    }

    // A `?` directly after an operand is the propagation operator unless it starts a conditional expression `c ? a : b`.
    // Tokens that cannot start an expression decide it at once; for the rest (`-`, `(`, `!`, an identifier ...) look ahead:
    // a `:` at bracket depth 0 before the expression ends means a conditional.
    bool TryOperatorFollows() const {
        switch (PeekTok().kind) {
            case Tok::Semi: case Tok::RParen: case Tok::RBracket: case Tok::RBrace: case Tok::Comma: case Tok::Colon:
            case Tok::Dot: case Tok::Question: case Tok::Eof:
            case Tok::Star: case Tok::Slash: case Tok::Percent: case Tok::EqEq: case Tok::NotEq: case Tok::Less: case Tok::LessEq:
            case Tok::Greater: case Tok::GreaterEq: case Tok::AndAnd: case Tok::OrOr:
                return true;
            default: break;
        }
        int depth = 0;
        for (size_t i = pos_ + 1; i < t_.size(); ++i) {
            switch (t_[i].kind) {
                case Tok::LParen: case Tok::LBracket: case Tok::LBrace: ++depth; break;
                case Tok::RParen: case Tok::RBracket: case Tok::RBrace: if (--depth < 0) return true; break;
                case Tok::Colon: if (depth == 0) return false; break;
                case Tok::Semi: case Tok::Comma: if (depth == 0) return true; break;
                case Tok::Eof: return true;
                default: break;
            }
        }
        return true;
    }

    // match (value) { None => 0, Some(x) => x + 1, _ => 2 }   (an expression; arms are `pattern => expression`, comma separated)
    ExprP ParseMatchExpr() {
        ExprP e = Make(EK::MatchExpr, Cur().loc);
        e->match = MakeStmt(SK::Match, Cur().loc);
        Stmt& s = *e->match;
        Advance();
        Expect(Tok::LParen, "'('");
        s.expr = ParseExpr();
        Expect(Tok::RParen, "')'");
        if (!Expect(Tok::LBrace, "'{'")) return e;
        while (Kind() != Tok::RBrace && Kind() != Tok::Eof) {
            SwitchCase sc;
            sc.loc = Cur().loc;
            if (Kind() == Tok::KwDefault) { Advance(); sc.isDefault = true; }
            else if (Kind() == Tok::Ident && Cur().text == "_" && PeekTok().kind == Tok::FatArrow) { Advance(); sc.isDefault = true; }
            else if (Kind() == Tok::Ident && IsVariantName(Cur().text) && PeekTok().kind != Tok::Dot) sc.pats.push_back(ParseVariantPat());
            else sc.labels.push_back(ParseTernary());
            if (panic_) return e;
            if (!Expect(Tok::FatArrow, "'=>'")) return e;
            StmtP y = MakeStmt(SK::Yield, Cur().loc);
            y->expr = ParseAssignment();
            if (panic_) return e;
            sc.body.push_back(std::move(y));
            s.cases.push_back(std::move(sc));
            if (!Accept(Tok::Comma)) break;
        }
        Expect(Tok::RBrace, "',' or '}'");
        return e;
    }

    // At `<`: is this `<T, U>(`, the explicit type arguments of a call? Pure token lookahead (types are identifiers, optional
    // nested <...>, [] and tuples), so `a < b` and `a < b > (c)`-style expressions are still comparisons unless the whole shape matches.
    bool IsGenericCallAhead() const {
        auto K = [&](size_t i) { return t_[std::min(i, t_.size() - 1)].kind; };
        size_t p = pos_;
        if (K(p) != Tok::Less) return false;
        int depth = 0;
        bool any = false;
        while (true) {
            Tok k = K(p);
            if (k == Tok::Less) ++depth;
            else if (k == Tok::Greater) --depth;
            else if (k == Tok::Shr) depth -= 2;
            else if (k == Tok::Ident || IsPrimitiveTypeTok(k)) any = true;
            else if (k == Tok::Comma || k == Tok::LBracket || k == Tok::RBracket || k == Tok::LParen || k == Tok::RParen || k == Tok::Amp) {}
            else return false;
            ++p;
            if (depth <= 0) break;
        }
        return depth == 0 && any && K(p) == Tok::LParen;
    }
    // `<T, U>` after a callee name (IsGenericCallAhead was true).
    void ParseTypeArgs(Expr& call) {
        Advance();   // '<'
        call.typeArgs.push_back(ParseType());
        while (!panic_ && Accept(Tok::Comma)) call.typeArgs.push_back(ParseType());
        if (panic_) return;
        Expect(Tok::Greater, "'>'");
    }

    ExprP ParsePostfix() {
        ExprP e = ParsePrimary();
        while (true) {
            Tok k = Kind();
            if (k == Tok::Less && e->kind == EK::Ident && IsGenericCallAhead()) {
                ExprP call = Make(EK::Call, e->loc);
                call->name = e->name;
                ParseTypeArgs(*call);
                if (panic_) return call;
                Advance();   // '('
                ParseArgs(*call);
                e = std::move(call);
            } else if (k == Tok::LParen) {
                if (e->kind != EK::Ident) {
                    Error(DiagCode::SyntaxError, Cur().loc, "only named functions can be called");
                    return e;
                }
                ExprP call = Make(EK::Call, e->loc);
                call->name = e->name;
                Advance();
                ParseArgs(*call);
                e = std::move(call);
            } else if (k == Tok::Dot) {
                SourceLoc loc = Cur().loc;
                Advance();
                if (Kind() != Tok::Ident) {
                    Error(DiagCode::UnexpectedToken, Cur().loc, "expected a member name after '.'");
                    return e;
                }
                std::string member = Cur().text;
                Advance();
                if (Kind() == Tok::LParen || (Kind() == Tok::Less && IsGenericCallAhead())) {
                    ExprP call = Make(EK::Call, loc);
                    call->isMethod = true;
                    call->name = member;
                    call->a = std::move(e);
                    if (Kind() == Tok::Less) { ParseTypeArgs(*call); if (panic_) return call; }
                    Advance();
                    ParseArgs(*call);
                    e = std::move(call);
                } else {
                    ExprP m = Make(EK::Member, loc);
                    m->name = member;
                    m->a = std::move(e);
                    e = std::move(m);
                }
            } else if (k == Tok::LBracket) {
                ExprP ix = Make(EK::Index, Cur().loc);
                Advance();
                ix->a = std::move(e);
                ix->b = ParseExpr();
                if (!Expect(Tok::RBracket, "']'")) { panic_ = true; return ix; }
                e = std::move(ix);
            } else if (k == Tok::Question && TryOperatorFollows()) {
                // `expr?`: propagate None / Error to the caller
                ExprP t = Make(EK::Try, Cur().loc);
                t->a = std::move(e);
                Advance();
                e = std::move(t);
            } else if (k == Tok::PlusPlus || k == Tok::MinusMinus) {
                ExprP u = Make(EK::Unary, Cur().loc);
                u->op = k;
                u->postfix = true;
                u->a = std::move(e);
                Advance();
                e = std::move(u);
            } else break;
        }
        return e;
    }

    // Call arguments: `expr`, or `name: expr` (named argument, DesignAdditions AL). An argument that starts with an identifier
    // followed by ':' cannot be anything else (the ':' of `c ? a : b` always follows a '?'), so one token of lookahead decides.
    // Named arguments come after all positional ones; the checker matches them against the parameters.
    void ParseArgs(Expr& call) {
        std::vector<ExprP>& args = call.args;
        if (Accept(Tok::RParen)) return;
        bool anyNamed = false;
        while (true) {
            if (Kind() == Tok::Ident && PeekTok().kind == Tok::Colon) {
                if (!anyNamed) {
                    anyNamed = true;
                    call.argNames.assign(args.size(), std::string());
                    call.argNameLocs.assign(args.size(), SourceLoc());
                }
                call.argNames.push_back(Cur().text);
                call.argNameLocs.push_back(Cur().loc);
                Advance();
                Advance();
            } else if (anyNamed) {
                if (Kind() != Tok::RParen)   // `F(a: 1,)`: the expression parser reports the missing argument
                    Error(DiagCode::SyntaxError, Cur().loc, "a positional argument cannot follow a named argument");
                call.argNames.emplace_back();
                call.argNameLocs.emplace_back();
            }
            args.push_back(ParseAssignment());
            if (panic_) return;
            if (Accept(Tok::Comma)) continue;
            Expect(Tok::RParen, "')' after arguments");
            return;
        }
    }

    ExprP ParsePrimary() {
        const Token& t = Cur();
        switch (t.kind) {
            case Tok::LBrace: {   // initializer list: {a, b, {c, d}}
                ExprP e = Make(EK::InitList, t.loc);
                Advance();
                while (Kind() != Tok::RBrace) {
                    e->args.push_back(ParseAssignment());
                    if (panic_) return e;
                    if (!Accept(Tok::Comma)) break;
                }
                if (!Expect(Tok::RBrace, "'}'")) panic_ = true;
                return e;
            }
            case Tok::IntLit: {
                ExprP e = Make(EK::IntLit, t.loc);
                e->ival = t.ival; e->litFlags = t.litFlags; e->name = t.text;
                Advance();
                return e;
            }
            case Tok::FloatLit: {
                ExprP e = Make(EK::FloatLit, t.loc);
                e->fval = t.fval; e->f32val = t.f32val; e->litFlags = t.litFlags; e->name = t.text;
                Advance();
                return e;
            }
            case Tok::StringLit: {
                ExprP e = Make(EK::StringLit, t.loc);
                e->str = t.text;
                Advance();
                return e;
            }
            case Tok::KwTrue: case Tok::KwFalse: {
                ExprP e = Make(EK::BoolLit, t.loc);
                e->bval = t.kind == Tok::KwTrue;
                Advance();
                return e;
            }
            case Tok::Ident: {
                ExprP e = Make(EK::Ident, t.loc);
                e->name = t.text;
                Advance();
                return e;
            }
            case Tok::LParen: {
                Advance();
                ExprP e = ParseExpr();
                if (Kind() == Tok::Comma) {   // tuple literal (a, b, ...)
                    ExprP tup = Make(EK::Tuple, t.loc);
                    tup->args.push_back(std::move(e));
                    while (Accept(Tok::Comma)) tup->args.push_back(ParseExpr());
                    Expect(Tok::RParen, "')'");
                    return tup;
                }
                Expect(Tok::RParen, "')'");
                return e;
            }
            default: break;
        }
        if (IsPrimitiveTypeTok(t.kind) && PeekTok().kind == Tok::LParen) {
            // functional cast / conversion: int32(x)
            ExprP e = Make(EK::Call, t.loc);
            e->name = t.text;
            Advance();
            Advance();
            ParseArgs(*e);
            return e;
        }
        if (t.kind == Tok::KwSync || t.kind == Tok::KwRace || t.kind == Tok::KwRush) return ParseGroup();
        if (t.kind == Tok::KwBranch) {
            Error(DiagCode::UnexpectedToken, t.loc, "'branch' is a statement and has no value; write it on its own: 'branch { Child(); }'");
            panic_ = true;
            Advance();
            return Make(EK::IntLit, t.loc);
        }
        if (t.kind == Tok::KwMatch) return ParseMatchExpr();
        Error(DiagCode::UnexpectedToken, t.loc, "expected an expression but found " + Describe(t));
        return Make(EK::IntLit, t.loc);
    }

    // sync { A(); B(); } / race { ... } / rush { ... } / branch { ... }: a brace list of coroutine calls
    ExprP ParseGroup() {
        const Token& t = Cur();
        ExprP e = Make(EK::Group, t.loc);
        switch (t.kind) {
            case Tok::KwSync: e->name = "sync"; break;
            case Tok::KwRace: e->name = "race"; break;
            case Tok::KwRush: e->name = "rush"; break;
            default: e->name = "branch"; break;
        }
        Advance();
        if (!Expect(Tok::LBrace, "'{'")) return e;
        while (Kind() != Tok::RBrace && Kind() != Tok::Eof) {
            e->args.push_back(ParseExpr());
            if (panic_) return e;
            if (!Expect(Tok::Semi, "';'")) return e;
        }
        Expect(Tok::RBrace, "'}'");
        return e;
    }

    // ---- statements ----------------------------------------------------------------------
    StmtP MakeStmt(SK k, const SourceLoc& loc) {
        StmtP s = std::make_unique<Stmt>();
        s->kind = k;
        s->loc = loc;
        return s;
    }

    StmtP ParseBlock() {
        StmtP b = MakeStmt(SK::Block, Cur().loc);
        if (!Expect(Tok::LBrace, "'{'")) { Sync(); return b; }
        while (Kind() != Tok::RBrace && Kind() != Tok::Eof) {
            size_t before = pos_;
            b->body.push_back(ParseStatement());
            if (panic_) Sync();
            if (pos_ == before) Advance();
        }
        Expect(Tok::RBrace, "'}'");
        return b;
    }

    StmtP ParseVarDecl(bool requireSemi) {
        StmtP s = MakeStmt(SK::VarDecl, Cur().loc);
        s->declType = ParseType();
        s->isConst = s->declType.isConst;
        if (Kind() != Tok::Ident) {
            ExpectedName("a variable name", false);
            return s;
        }
        s->name = Cur().text;
        s->loc = Cur().loc;
        Advance();
        ParseArrayDims(s->declType);
        if (Accept(Tok::Assign)) s->expr = ParseExpr();
        if (Kind() == Tok::Comma) {
            Error(DiagCode::SyntaxError, Cur().loc, "declare one variable per statement");
            return s;
        }
        if (requireSemi) Expect(Tok::Semi, "';'");
        return s;
    }

    // (T a, U b) = expr;
    StmtP ParseUnpack() {
        StmtP s = MakeStmt(SK::Unpack, Cur().loc);
        Advance();   // (
        while (true) {
            Param p;
            p.type = ParseType();
            if (panic_) return s;
            if (Kind() != Tok::Ident) { ExpectedName("a variable name", false); return s; }
            p.name = Cur().text;
            p.loc = Cur().loc;
            Advance();
            s->unpack.push_back(std::move(p));
            if (Accept(Tok::Comma)) continue;
            if (!Expect(Tok::RParen, "')'")) return s;
            break;
        }
        if (!Expect(Tok::Assign, "'='")) return s;
        s->expr = ParseExpr();
        Expect(Tok::Semi, "';'");
        return s;
    }

    StmtP ParseStatement() {
        const Token& t = Cur();
        SourceLoc loc = t.loc;
        switch (t.kind) {
            case Tok::LBrace: return ParseBlock();
            case Tok::Semi: { Advance(); return MakeStmt(SK::Empty, loc); }
            case Tok::Pragma: {
                pendingPragma_ = t.text == "vectorize" ? 1 : 2;
                Advance();
                Tok k = Kind();
                if (k != Tok::KwFor && k != Tok::KwWhile && k != Tok::KwDo) {
                    sink_.Warning(DiagCode::UnknownPragma, loc, "#pragma " + t.text + " only applies to a loop; ignored");
                    pendingPragma_ = 0;
                }
                return ParseStatement();
            }
            case Tok::KwIf: {
                StmtP s = MakeStmt(SK::If, loc);
                Advance();
                Expect(Tok::LParen, "'('");
                s->expr = ParseExpr();
                Expect(Tok::RParen, "')'");
                s->thenS = ParseStatement();
                if (Accept(Tok::KwElse)) s->elseS = ParseStatement();
                return s;
            }
            case Tok::KwWhile: {
                StmtP s = MakeStmt(SK::While, loc);
                s->pragma = pendingPragma_; pendingPragma_ = 0;
                Advance();
                Expect(Tok::LParen, "'('");
                s->expr = ParseExpr();
                Expect(Tok::RParen, "')'");
                s->thenS = ParseStatement();
                return s;
            }
            case Tok::KwDo: {
                StmtP s = MakeStmt(SK::DoWhile, loc);
                s->pragma = pendingPragma_; pendingPragma_ = 0;
                Advance();
                s->thenS = ParseStatement();
                Expect(Tok::KwWhile, "'while'");
                Expect(Tok::LParen, "'('");
                s->expr = ParseExpr();
                Expect(Tok::RParen, "')'");
                Expect(Tok::Semi, "';'");
                return s;
            }
            case Tok::KwFor: {
                StmtP s = MakeStmt(SK::For, loc);
                s->pragma = pendingPragma_; pendingPragma_ = 0;
                Advance();
                Expect(Tok::LParen, "'('");
                if (IsForEachHead()) return ParseForEach(std::move(s));
                if (Kind() == Tok::Ident && t_[std::min(pos_ + 1, t_.size() - 1)].kind == Tok::Colon) {
                    Error(DiagCode::UnexpectedToken, Cur().loc, "a 'for' loop over a sequence needs the element type: for (T " + Cur().text + " : sequence)");
                    return s;
                }
                if (Kind() == Tok::Semi) { Advance(); }
                else if (IsDeclStart()) s->init = ParseVarDecl(true);
                else {
                    StmtP e = MakeStmt(SK::ExprStmt, Cur().loc);
                    e->expr = ParseExpr();
                    Expect(Tok::Semi, "';'");
                    s->init = std::move(e);
                }
                if (Kind() != Tok::Semi) s->expr = ParseExpr();
                Expect(Tok::Semi, "';'");
                if (Kind() != Tok::RParen) s->stepExpr = ParseExpr();
                Expect(Tok::RParen, "')'");
                s->thenS = ParseStatement();
                return s;
            }
            case Tok::KwSwitch: return ParseSwitch(false);
            case Tok::KwBreak: { Advance(); Expect(Tok::Semi, "';'"); return MakeStmt(SK::Break, loc); }
            case Tok::KwContinue: { Advance(); Expect(Tok::Semi, "';'"); return MakeStmt(SK::Continue, loc); }
            case Tok::KwReturn: {
                StmtP s = MakeStmt(SK::Return, loc);
                Advance();
                if (Kind() != Tok::Semi) s->expr = ParseExpr();
                Expect(Tok::Semi, "';'");
                return s;
            }
            case Tok::KwDefer: {
                StmtP s = MakeStmt(SK::Defer, loc);
                Advance();
                if (Kind() != Tok::LBrace) {
                    Error(DiagCode::SyntaxError, Cur().loc, "'defer' must be followed by a block");
                    return s;
                }
                s->thenS = ParseBlock();
                return s;
            }
            case Tok::KwCheckpoint: {
                StmtP s = MakeStmt(SK::Checkpoint, loc);
                Advance();
                if (Kind() != Tok::Ident) { Error(DiagCode::UnexpectedToken, Cur().loc, "expected a checkpoint name"); return s; }
                s->name = Cur().text;
                Advance();
                Expect(Tok::Colon, "':' after checkpoint name");
                return s;
            }
            case Tok::KwMatch: return ParseSwitch(true);
            case Tok::KwSync: case Tok::KwRace: case Tok::KwRush: case Tok::KwBranch: {
                StmtP s = MakeStmt(SK::ExprStmt, loc);
                s->expr = ParseGroup();
                if (!panic_) Accept(Tok::Semi);   // the closing brace already ends the statement
                return s;
            }
            case Tok::LParen: {
                int cls = ClassifyParenStatement();
                if (cls == 1) return ParseVarDecl(true);
                if (cls == 2) return ParseUnpack();
                break;
            }
            case Tok::KwStruct:
                Unsupported(loc, "local struct declarations");
                panic_ = true;
                return MakeStmt(SK::Empty, loc);
            default: break;
        }
        if (IsDeclStart()) return ParseVarDecl(true);
        StmtP s = MakeStmt(SK::ExprStmt, loc);
        s->expr = ParseExpr();
        if (!panic_) Expect(Tok::Semi, "';'");
        return s;
    }

    static bool IsVariantName(const std::string& n) { return n == "None" || n == "Some" || n == "Ok" || n == "Error"; }

    // None | Some(x) | Ok(x) | Ok() | Error(e); `_` binds nothing.
    VariantPat ParseVariantPat() {
        VariantPat p;
        p.loc = Cur().loc;
        p.name = Cur().text;
        Advance();
        if (Accept(Tok::LParen)) {
            p.hasParens = true;
            if (Kind() == Tok::Ident) {
                if (Cur().text != "_") p.bind = Cur().text;
                Advance();
            }
            Expect(Tok::RParen, "')'");
        }
        return p;
    }

    StmtP ParseSwitch(bool isMatch) {
        StmtP s = MakeStmt(isMatch ? SK::Match : SK::Switch, Cur().loc);
        Advance();
        Expect(Tok::LParen, "'('");
        s->expr = ParseExpr();
        Expect(Tok::RParen, "')'");
        if (!Expect(Tok::LBrace, "'{'")) return s;
        while (Kind() != Tok::RBrace && Kind() != Tok::Eof) {
            SwitchCase sc;
            sc.loc = Cur().loc;
            while (Kind() == Tok::KwCase || Kind() == Tok::KwDefault) {
                if (Accept(Tok::KwCase)) {
                    if (isMatch && Kind() == Tok::Ident && IsVariantName(Cur().text) && PeekTok().kind != Tok::Dot) sc.pats.push_back(ParseVariantPat());
                    else sc.labels.push_back(ParseTernary());
                } else { Advance(); sc.isDefault = true; }
                Expect(Tok::Colon, "':'");
                if (panic_) break;
            }
            if (panic_) { Sync(); continue; }
            if (sc.labels.empty() && sc.pats.empty() && !sc.isDefault) {
                Error(DiagCode::UnexpectedToken, Cur().loc, isMatch ? "expected 'case' or 'default' inside match" : "expected 'case' or 'default' inside switch");
                Sync();
                continue;
            }
            while (Kind() != Tok::KwCase && Kind() != Tok::KwDefault && Kind() != Tok::RBrace && Kind() != Tok::Eof) {
                size_t before = pos_;
                sc.body.push_back(ParseStatement());
                if (panic_) Sync();
                if (pos_ == before) Advance();
            }
            s->cases.push_back(std::move(sc));
        }
        Expect(Tok::RBrace, "'}'");
        return s;
    }

    // ---- top level --------------------------------------------------------------------------
    static bool KnownAttribute(const std::string& n) {
        return n == "Expose" || n == "Category" || n == "Tooltip" || n == "Range" || n == "ReadOnly" || n == "Hidden";
    }

    std::vector<AttributeSyntax> ParseAttributes() {
        std::vector<AttributeSyntax> attrs;
        while (Kind() == Tok::LBracket) {
            AttributeSyntax a;
            a.loc = Cur().loc;
            Advance();
            if (Kind() != Tok::Ident) { Error(DiagCode::UnexpectedToken, Cur().loc, "expected an attribute name"); Sync(); return attrs; }
            a.name = Cur().text;
            Advance();
            if (!KnownAttribute(a.name))
                sink_.Error(DiagCode::UnknownAttribute, a.loc,
                            "unknown attribute '" + a.name + "'; attributes are reserved for editor metadata (Expose, Category, Tooltip, Range, ReadOnly, Hidden)");
            if (Accept(Tok::LParen)) {
                if (!Accept(Tok::RParen)) {
                    while (true) {
                        a.args.push_back(ParseAssignment());
                        if (panic_) break;
                        if (Accept(Tok::Comma)) continue;
                        Expect(Tok::RParen, "')'");
                        break;
                    }
                }
            }
            Expect(Tok::RBracket, "']'");
            if (panic_) { Sync(); return attrs; }
            attrs.push_back(std::move(a));
        }
        return attrs;
    }

    void ParseTopLevel() {
        if (Kind() == Tok::Pragma) {
            sink_.Warning(DiagCode::UnknownPragma, Cur().loc, "#pragma " + Cur().text + " only applies to a loop; ignored");
            Advance();
            return;
        }
        SourceLoc startLoc = Cur().loc;
        std::vector<AttributeSyntax> attrs = ParseAttributes();
        if (panic_) { Sync(); return; }
        Tok k = Kind();
        if (k == Tok::KwNative && PeekTok().kind == Tok::KwStruct) {
            if (!attrs.empty()) sink_.Error(DiagCode::InvalidDeclaration, startLoc, "attributes only apply to global variables");
            Advance(); Advance();
            auto d = std::make_unique<NativeStructDecl>();
            d->loc = Cur().loc;
            if (Kind() != Tok::Ident) { Error(DiagCode::UnexpectedToken, Cur().loc, "expected a type name"); Sync(); return; }
            d->name = Cur().text;
            Advance();
            Expect(Tok::Semi, "';'");
            if (panic_) { Sync(); return; }
            unit_.natives.push_back(std::move(d));
            return;
        }
        if (k == Tok::KwEnum) {
            if (!attrs.empty()) sink_.Error(DiagCode::InvalidDeclaration, startLoc, "attributes only apply to global variables");
            ParseEnum();
            if (panic_) Sync();
            return;
        }
        if (k == Tok::KwStruct) {
            if (!attrs.empty()) sink_.Error(DiagCode::InvalidDeclaration, startLoc, "attributes only apply to global variables");
            ParseStruct();
            if (panic_) Sync();
            return;
        }
        if (k == Tok::KwTransient || k == Tok::KwExtern || k == Tok::KwGlobal || k == Tok::KwConst) {
            ParseGlobal(std::move(attrs));
            if (panic_) Sync();
            return;
        }
        if (!attrs.empty()) sink_.Error(DiagCode::InvalidDeclaration, startLoc, "attributes only apply to global variables");
        ParseFunction();
        if (panic_) Sync();
    }

    void ParseStruct() {
        auto d = std::make_unique<StructDecl>();
        d->loc = Cur().loc;
        Advance();   // struct
        if (Kind() != Tok::Ident) { Error(DiagCode::UnexpectedToken, Cur().loc, "expected a struct name"); return; }
        d->name = Cur().text;
        d->loc = Cur().loc;
        Advance();
        if (!Expect(Tok::LBrace, "'{'")) return;
        while (Kind() != Tok::RBrace && Kind() != Tok::Eof) {
            StructFieldDecl f;
            f.loc = Cur().loc;
            if (!StartsType()) { Error(DiagCode::UnexpectedToken, Cur().loc, "expected a field type but found " + Describe(Cur())); return; }
            f.type = ParseType();
            if (panic_ || !f.type.valid) return;
            if (Kind() != Tok::Ident) { Error(DiagCode::UnexpectedToken, Cur().loc, "expected a field name"); return; }
            f.name = Cur().text;
            f.loc = Cur().loc;
            Advance();
            ParseArrayDims(f.type);
            if (!Expect(Tok::Semi, "';'")) return;
            d->fields.push_back(std::move(f));
        }
        if (!Expect(Tok::RBrace, "'}'")) return;
        Accept(Tok::Semi);
        unit_.structs.push_back(std::move(d));
    }

    void ParseEnum() {
        auto d = std::make_unique<EnumDecl>();
        d->loc = Cur().loc;
        Advance();   // enum
        if (!Accept(Tok::KwClass)) {
            Error(DiagCode::SyntaxError, Cur().loc, "only scoped enumerations are supported: write 'enum class Name'");
            return;
        }
        if (Kind() != Tok::Ident) { Error(DiagCode::UnexpectedToken, Cur().loc, "expected an enum name"); return; }
        d->name = Cur().text;
        d->loc = Cur().loc;
        Advance();
        if (Accept(Tok::Colon)) d->underlying = ParseType();
        if (Kind() == Tok::Ident && Cur().text == "flags") { d->flags = true; Advance(); }
        if (!Expect(Tok::LBrace, "'{'")) return;
        while (Kind() != Tok::RBrace && Kind() != Tok::Eof) {
            EnumMemberSyntax m;
            if (Kind() != Tok::Ident) { Error(DiagCode::UnexpectedToken, Cur().loc, "expected an enumerator name"); return; }
            m.name = Cur().text;
            m.loc = Cur().loc;
            Advance();
            if (Accept(Tok::Assign)) m.value = ParseTernary();
            d->members.push_back(std::move(m));
            if (!Accept(Tok::Comma)) break;
        }
        Expect(Tok::RBrace, "'}'");
        Accept(Tok::Semi);
        if (!panic_) unit_.enums.push_back(std::move(d));
    }

    void ParseGlobal(std::vector<AttributeSyntax> attrs) {
        auto g = std::make_unique<GlobalDecl>();
        g->loc = Cur().loc;
        g->attrs = std::move(attrs);
        bool sawGlobal = false;
        while (true) {
            Tok k = Kind();
            if (k == Tok::KwTransient && !g->transient) { g->transient = true; Advance(); }
            else if (k == Tok::KwExtern && !g->isExtern) { g->isExtern = true; Advance(); }
            else if (k == Tok::KwConst && !g->isConst) { g->isConst = true; Advance(); }
            else if (k == Tok::KwGlobal && !sawGlobal) { sawGlobal = true; Advance(); }
            else break;
        }
        if (!sawGlobal && !g->isConst) {
            Error(DiagCode::SyntaxError, Cur().loc, "expected 'global' in global variable declaration");
            return;
        }
        g->type = ParseType();
        if (g->type.isConst) { g->isConst = true; }
        if (Kind() != Tok::Ident) { ExpectedName("a variable name", false); return; }
        g->name = Cur().text;
        g->loc = Cur().loc;
        Advance();
        ParseArrayDims(g->type);
        if (Accept(Tok::Assign)) g->init = ParseExpr();
        Expect(Tok::Semi, "';'");
        if (!panic_) unit_.globals.push_back(std::move(g));
    }

    void ParseFunction() {
        auto f = std::make_unique<FunctionDecl>();
        f->loc = Cur().loc;
        bool seenExec = false;
        while (true) {
            Tok k = Kind();
            const SourceLoc& l = Cur().loc;
            if (k == Tok::KwPure || k == Tok::KwDeterministic) {
                if (seenExec) sink_.Error(DiagCode::InvalidModifierPlacement, l, "'pure'/'deterministic' must come before 'async'/'safe'/'coroutine'");
                if (k == Tok::KwPure) f->pure = true; else f->deterministic = true;
                Advance();
            } else if (k == Tok::KwAsync) {
                if (f->async) sink_.Error(DiagCode::InvalidModifierPlacement, l, "duplicate 'async'");
                seenExec = true; f->async = true; Advance();
            } else if (k == Tok::KwSafe) {
                if (!f->async || f->safe || f->coroutine)
                    sink_.Error(DiagCode::InvalidModifierPlacement, l, "'safe' must directly follow 'async' (write 'async safe coroutine')");
                seenExec = true; f->safe = true; Advance();
            } else if (k == Tok::KwCoroutine) {
                if (f->coroutine) sink_.Error(DiagCode::InvalidModifierPlacement, l, "duplicate 'coroutine'");
                seenExec = true; f->coroutine = true; Advance();
            } else break;
        }
        if (f->async && !f->coroutine)
            sink_.Error(DiagCode::InvalidModifierPlacement, f->loc, "'async' is only valid on a coroutine: write 'async coroutine'");
        if (f->pure && f->coroutine)
            sink_.Error(DiagCode::InvalidModifierPlacement, f->loc, "a 'pure' function cannot be a coroutine");
        if (!StartsType()) { Error(DiagCode::UnexpectedToken, Cur().loc, "expected a declaration but found " + Describe(Cur())); return; }
        f->ret = ParseType();
        if (panic_) return;
        if (Kind() == Tok::KwOperator) {
            f->loc = Cur().loc;
            Advance();
            switch (Kind()) {
                case Tok::Plus: case Tok::Minus: case Tok::Star: case Tok::Slash: case Tok::Percent: case Tok::EqEq: case Tok::NotEq:
                case Tok::Less: case Tok::LessEq: case Tok::Greater: case Tok::GreaterEq: case Tok::Amp: case Tok::Pipe:
                case Tok::Caret: case Tok::Shl: case Tok::Shr: case Tok::Bang: case Tok::Tilde:
                    f->name = std::string("operator") + TokName(Kind());
                    Advance();
                    break;
                default:
                    Error(DiagCode::UnexpectedToken, Cur().loc, "expected an overloadable operator after 'operator' (&& and || cannot be overloaded)");
                    return;
            }
        } else {
            if (Kind() != Tok::Ident) { ExpectedName("a function name", true); return; }
            f->name = Cur().text;
            f->loc = Cur().loc;
            Advance();
        }
        if (!Expect(Tok::LParen, "'('")) return;
        if (!Accept(Tok::RParen)) {
            while (true) {
                Param p;
                p.loc = Cur().loc;
                p.type = ParseType();
                if (panic_) return;
                if (Kind() != Tok::Ident) { Error(DiagCode::UnexpectedToken, Cur().loc, "expected a parameter name but found " + Describe(Cur())); return; }
                p.name = Cur().text;
                p.loc = Cur().loc;
                Advance();
                ParseArrayDims(p.type);
                if (panic_) return;
                if (Accept(Tok::Assign)) {   // default argument
                    p.defaultValue = ParseTernary();
                    if (panic_) return;
                }
                f->params.push_back(std::move(p));
                if (Accept(Tok::Comma)) continue;
                if (!Expect(Tok::RParen, "')'")) return;
                break;
            }
        }
        if (Kind() == Tok::KwSuspend) {
            if (!(f->async && f->coroutine))
                sink_.Error(DiagCode::InvalidModifierPlacement, Cur().loc, "'suspend' is only valid on an 'async coroutine' declaration");
            f->suspend = true;
            Advance();
        }
        if (Kind() == Tok::Semi) { Advance(); }
        else if (Kind() == Tok::LBrace) {
            f->body = ParseBlock();
        } else {
            Error(DiagCode::UnexpectedToken, Cur().loc, "expected '{' or ';' after function declaration but found " + Describe(Cur()));
            return;
        }
        if (!panic_) unit_.functions.push_back(std::move(f));
    }
};

}  // namespace

ExprP ParseExpressionText(const std::string& text, DiagSink& sink) {
    std::vector<Token> toks;
    Lex(0, text, sink, toks);
    if (sink.HasErrors()) return nullptr;
    Unit unit;
    Parser p(toks, sink, unit);
    return p.ParseSingleExpression();
}

bool ParseTypeText(const std::string& text, TypeSyntax& out, DiagSink& sink) {
    std::vector<Token> toks;
    Lex(0, text, sink, toks);
    if (sink.HasErrors()) return false;
    Unit unit;
    Parser p(toks, sink, unit);
    return p.ParseTypeOnly(out);
}

bool Parse(std::vector<Token>& tokens, DiagSink& sink, Unit& out) {
    uint32_t before = sink.errors;
    Parser p(tokens, sink, out);
    p.ParseUnit();
    return sink.errors == before;
}

}  // namespace detail
}  // namespace rscript
