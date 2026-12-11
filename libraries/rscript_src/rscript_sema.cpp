// rscript_sema.cpp - semantic analysis: declarations, types, overload resolution, statements,
// effect checking (pure / safe), persistence checks. Annotates the AST in place for the code generator.
#ifndef RSCRIPT_INTERNAL
#define RSCRIPT_INTERNAL
#endif
#include <set>
#include "../rscript.h"

#include <cmath>
#include <limits>

namespace rscript {
namespace detail {

namespace {

constexpr int kRankNone = 1000;

struct NativeSig {
    const NativeFunction* fn = nullptr;
    std::vector<TypeId> params;
    std::vector<std::vector<CallbackSig>> callbacks;   // per parameter: the accepted handler signatures of a callback parameter
    std::vector<std::shared_ptr<const Expr>> defaults;   // per parameter: checked default value (filled on first use)
    size_t minArgs = 0;                                // parameters without a default form a prefix
    std::vector<std::string> names;
    TypeId ret = tid::Void;
    bool ok = false;
    std::string why;                                   // set when the native is unusable (an unresolvable type); it is left out of lookup
    int32_t refIndex = -1;
};

enum class CallCtx { Plain, Spawn, Await };

class Checker {
public:
    Checker(Unit& u, const NativeRegistry& r, DiagSink& s, SemaOut& o)
        : unit_(u), reg_(r), sink_(s), out_(o), types_(o.types) {}

    bool Run() {
        uint32_t before = sink_.errors;
        SetupHandles();
        SetupNativeStructsAndEnums();
        SetupNatives();
        DeclareNativeStructs();
        DeclareEnums();
        DeclareStructs();
        DeclareGlobals();
        DeclareFunctions();
        CheckParamDefaults();
        CheckFunctionBodies();
        CheckGlobalInits();
        Effects();
        return sink_.errors == before;
    }

private:
    Unit& unit_;
    const NativeRegistry& reg_;
    DiagSink& sink_;
    SemaOut& out_;
    TypeTable& types_;

    std::vector<NativeSig> nativeSigs_;
    std::unordered_map<std::string, std::vector<int32_t>> nativesByName_;
    std::unordered_map<std::string, std::vector<std::string>> excludedByName_;   // natives left out because a type did not resolve: name -> reasons
    std::unordered_map<std::string, int32_t> globalByName_;
    std::unordered_map<std::string, std::vector<int32_t>> funcsByName_;

    // current function state
    FuncSym* cur_ = nullptr;
    bool inInit_ = false;
    std::vector<std::unordered_map<std::string, int32_t>> scopes_;
    int loopDepth_ = 0;
    int breakDepth_ = 0;
    int deferDepth_ = 0;
    const Expr* allowedAwait_ = nullptr;
    std::string pendingCheckpoint_;
    SourceLoc pendingCheckpointLoc_;
    std::set<std::string> checkpointNames_;
    std::vector<EnumValue>* curEnumValues_ = nullptr;

    // Option<T> and Result<T, E> are compiler-synthesised structs (flattened like any struct value):
    //   Option<T>:    { bool $has;  T $value }
    //   Result<T, E>: { bool $ok;   T $value (absent for void), E $error }
    // Unused payload fields are always zero, so field-wise equality and persistence work unchanged.
    struct VariantInfo { int kind = 0; TypeId t = tid::Void; TypeId e = tid::Void; uint32_t valueSlot = 0, errorSlot = 0; };   // kind 1 Option, 2 Result
    std::unordered_map<TypeId, VariantInfo> variants_;
    const VariantInfo* VariantOf(TypeId t) const {
        auto it = variants_.find(t);
        return it == variants_.end() ? nullptr : &it->second;
    }
    // Tuples (A, B, ...) are synthesised structs with positional fields $0, $1, ...
    std::unordered_map<TypeId, std::vector<TypeId>> tuples_;
    bool IsVariantLike(TypeId t) const { return variants_.count(t) != 0 || tuples_.count(t) != 0; }
    // RaceResult<T1, T2, ...>: { int32 $winner; Ti $v<i> for every non-void Ti } (result of `race`)
    std::unordered_map<TypeId, std::vector<TypeId>> races_;
    int groupCount_ = 0;
    TypeId RaceOf(const std::vector<TypeId>& ch) {
        std::string name = "RaceResult<";
        for (size_t i = 0; i < ch.size(); ++i) { if (i) name += ", "; name += TN(ch[i]); }
        name += ">";
        TypeId existing = types_.Find(name);
        if (existing != tid::Error) return existing;
        std::vector<StructField> fields;
        StructField f;
        f.name = "$winner"; f.type = tid::I32; fields.push_back(f);
        for (size_t i = 0; i < ch.size(); ++i) if (ch[i] != tid::Void) { f.name = "$v" + std::to_string(i); f.type = ch[i]; fields.push_back(f); }
        TypeId id = types_.AddStruct(name, std::move(fields));
        races_[id] = ch;
        return id;
    }
    TypeId TupleOf(const std::vector<TypeId>& el) {
        std::string name = "(";
        for (size_t i = 0; i < el.size(); ++i) { if (i) name += ", "; name += TN(el[i]); }
        name += ")";
        TypeId existing = types_.Find(name);
        if (existing != tid::Error) return existing;
        std::vector<StructField> fields;
        for (size_t i = 0; i < el.size(); ++i) { StructField f; f.name = "$" + std::to_string(i); f.type = el[i]; fields.push_back(f); }
        TypeId id = types_.AddStruct(name, std::move(fields));
        tuples_[id] = el;
        return id;
    }

    // Span<T> / ReadOnlySpan<T>: a view of a dynamic array, synthesised as { int64 $h (array handle), uint32 $first, uint32 $len }.
    // It owns nothing; element access goes through the array (bounds-checked against the span and against the array's current
    // length, a stale handle faults), so a span can never touch freed memory.
    struct SpanInfo { TypeId elem = 0; bool ro = false; };
    std::unordered_map<TypeId, SpanInfo> spans_;
    TypeId SpanOf(TypeId elem, bool ro) {
        const std::string name = std::string(ro ? "ReadOnlySpan<" : "Span<") + types_.Name(elem) + ">";
        TypeId existing = types_.Find(name);
        if (existing != tid::Error) return existing;
        std::vector<StructField> fields;
        StructField f;
        f.name = "$h"; f.type = tid::I64; fields.push_back(f);
        f.name = "$first"; f.type = tid::U32; fields.push_back(f);
        f.name = "$len"; f.type = tid::U32; fields.push_back(f);
        TypeId id = types_.AddStruct(name, std::move(fields));
        SpanInfo si;
        si.elem = elem; si.ro = ro;
        spans_[id] = si;
        return id;
    }
    // An array variable that may not be written through a span: a read-only parameter, a const local or a const global.
    bool ReadOnlyArrayExpr(const Expr& e) const {
        if (e.kind != EK::Ident) return false;
        if (e.ref == Ref::Local) {
            if (!cur_) return false;
            const LocalSym& l = cur_->locals[static_cast<size_t>(e.index)];
            return l.isConst || (l.isParam && l.refKind != 2);
        }
        if (e.ref == Ref::Global) return (out_.globals[static_cast<size_t>(e.index)].flags & kGlobalConst) != 0;
        return false;
    }
    // Implicit span conversions: 1 = array variable -> Span<T> / ReadOnlySpan<T>, 2 = Span<T> -> ReadOnlySpan<T>, 0 = none.
    int SpanConv(const Expr& e, TypeId to) const {
        auto tp = spans_.find(to);
        if (tp == spans_.end()) return 0;
        if (types_.Get(e.type).kind == TypeKind::DynArray) {
            if (types_.Get(e.type).elem != tp->second.elem) return 0;
            if (e.kind != EK::Ident) return 0;                     // a temporary array has no owner that keeps it alive
            if (!tp->second.ro && ReadOnlyArrayExpr(e)) return 0;
            return 1;
        }
        auto fp = spans_.find(e.type);
        if (fp != spans_.end() && fp->second.elem == tp->second.elem && !fp->second.ro && tp->second.ro) return 2;
        return 0;
    }

    // ---- small helpers ---------------------------------------------------------
    TypeKind K(TypeId t) const { return types_.Get(t).kind; }
    uint8_t Bits(TypeId t) const { return types_.Get(t).bits; }
    std::string TN(TypeId t) const {
        if (t == tid::IntLit) return "integer literal";
        if (t == tid::FloatLit) return "float literal";
        return types_.Name(t);
    }
    int quiet_ = 0;   // > 0: speculative constant evaluation (switch labels), diagnostics are dropped
    void Err(DiagCode c, const SourceLoc& l, const std::string& m, std::vector<std::string> notes = {}) {
        if (quiet_ > 0) return;
        sink_.Error(c, l, m, std::move(notes));
    }

    bool Fits(TypeId t, int64_t v) const {
        TypeKind k = K(t);
        uint8_t b = Bits(t);
        if (k == TypeKind::Int) {
            if (b == 64) return true;
            int64_t lim = static_cast<int64_t>(1) << (b - 1);
            return v >= -lim && v < lim;
        }
        if (k == TypeKind::UInt) {
            if (v < 0) return false;
            if (b == 64) return true;
            return v <= (static_cast<int64_t>(1) << b) - 1;
        }
        return false;
    }

    bool ImplicitConvertible(TypeId from, TypeId to) const {
        if (from == to) return true;
        TypeKind kf = K(from), kt = K(to);
        uint8_t bf = Bits(from), bt = Bits(to);
        if (kf == TypeKind::Int && kt == TypeKind::Int) return bt > bf;
        if (kf == TypeKind::UInt && kt == TypeKind::UInt) return bt > bf;
        if (kf == TypeKind::UInt && kt == TypeKind::Int) return bt > bf;
        if (kf == TypeKind::Float && kt == TypeKind::Float) return from == tid::F32 && to == tid::F64;
        if (kf == TypeKind::Handle && kt == TypeKind::Handle) return types_.IsHandleBase(to, from);   // upcast only
        if ((kf == TypeKind::Int || kf == TypeKind::UInt) && kt == TypeKind::Float)
            return (to == tid::F32 && bf <= 16) || (to == tid::F64 && bf <= 32);
        return false;
    }

    // Maximum number of 8-byte slots one fixed-size array may occupy (a value lives in the register file / globals).
    static constexpr uint64_t kMaxArraySlots = 16384;
    static constexpr uint64_t kMaxArrayStride = 65535;
    static constexpr uint32_t kMaxDynElemSlots = 4096;   // slots of one element of a dynamic array

    // ---- constant integer expressions for array sizes (DesignAdditions AH) ----------------------------------------------
    // Integer literals, unary + - ~ !, the arithmetic / shift / bitwise / comparison / logical binary operators, the conditional operator and
    // references to integer `const` globals (in any declaration order; cycles are reported). Evaluated in int64 with overflow checks.
    enum class ConstState : uint8_t { Idle, Active, Done, Failed };
    struct ConstGlobal { GlobalDecl* decl = nullptr; ConstState state = ConstState::Idle; int64_t value = 0; };
    std::unordered_map<std::string, ConstGlobal> constGlobals_;
    bool constGlobalsBuilt_ = false;
    int constInitDepth_ = 0;   // > 0 while a const global's initializer is evaluated: locals are not visible there

    bool IsIntegerTypeName(const TypeSyntax& t) const {
        static const char* const kNames[] = {"int8", "int16", "int32", "int64", "uint8", "uint16", "uint32", "uint64"};
        if (t.isDynArray || t.isRef || !t.dims.empty() || !t.args.empty()) return false;
        for (const char* n : kNames) if (t.name == n) return true;
        return false;
    }

    // ---- constant string expressions for switch labels (DesignAdditions AO) ----------------------------------------------
    // String literals, `string` `const` globals (in any declaration order; cycles fail) and `+` of those.
    std::unordered_map<std::string, ConstGlobal> constStrGlobals_;
    std::unordered_map<std::string, std::string> constStrValues_;
    bool constStrBuilt_ = false;

    static bool IsStringTypeName(const TypeSyntax& t) {
        return !t.isDynArray && !t.isRef && t.dims.empty() && t.args.empty() && t.name == "string";
    }

    bool EvalConstString(const Expr& e, std::string& out) {
        switch (e.kind) {
            case EK::StringLit: out = e.str; return true;
            case EK::Ident: {
                if (constInitDepth_ == 0 && FindLocal(e.name) >= 0) return false;   // a local shadows the global
                if (!constStrBuilt_) {
                    constStrBuilt_ = true;
                    for (auto& g : unit_.globals) if (g->isConst && g->init && IsStringTypeName(g->type)) constStrGlobals_.emplace(g->name, ConstGlobal{g.get(), ConstState::Idle, 0});
                }
                auto it = constStrGlobals_.find(e.name);
                if (it == constStrGlobals_.end()) return false;
                ConstGlobal& cg = it->second;
                if (cg.state == ConstState::Done) { out = constStrValues_[e.name]; return true; }
                if (cg.state != ConstState::Idle) return false;   // Active = a cycle, Failed = not constant
                cg.state = ConstState::Active;
                std::string v;
                ++constInitDepth_;
                const bool ok = EvalConstString(*cg.decl->init, v);
                --constInitDepth_;
                if (!ok) { cg.state = ConstState::Failed; return false; }
                cg.state = ConstState::Done;
                constStrValues_[e.name] = v;
                out = std::move(v);
                return true;
            }
            case EK::Binary: {
                if (e.op != Tok::Plus || !e.a || !e.b) return false;
                std::string l, r;
                if (!EvalConstString(*e.a, l) || !EvalConstString(*e.b, r)) return false;
                out = l + r;
                return true;
            }
            default: return false;
        }
    }

    bool EvalConstInt(const Expr& e, int64_t& out) {
        switch (e.kind) {
            case EK::IntLit:
                if (e.ival > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
                    Err(DiagCode::ConstantOutOfRange, e.loc, "constant is too large for an array size");
                    return false;
                }
                out = static_cast<int64_t>(e.ival);
                return true;
            case EK::Ident: {
                if (constInitDepth_ == 0 && FindLocal(e.name) >= 0) {   // a local of that name shadows the global: it is not a constant
                    Err(DiagCode::ConstantRequired, e.loc, "'" + e.name + "' is a local variable, not a constant integer; an array size must be an integer literal, an integer 'const' global or an expression of those");
                    return false;
                }
                if (!constGlobalsBuilt_) {
                    constGlobalsBuilt_ = true;
                    for (auto& g : unit_.globals) if (g->isConst && g->init) constGlobals_.emplace(g->name, ConstGlobal{g.get(), ConstState::Idle, 0});
                }
                auto it = constGlobals_.find(e.name);
                if (it == constGlobals_.end()) {
                    Err(DiagCode::ConstantRequired, e.loc, "'" + e.name + "' is not a constant integer; an array size must be an integer literal, an integer 'const' global or an expression of those");
                    return false;
                }
                ConstGlobal& cg = it->second;
                if (cg.state == ConstState::Done) { out = cg.value; return true; }
                if (cg.state == ConstState::Failed) return false;
                if (cg.state == ConstState::Active) {
                    Err(DiagCode::ConstantRequired, e.loc, "const global '" + e.name + "' depends on itself");
                    cg.state = ConstState::Failed;
                    return false;
                }
                if (!IsIntegerTypeName(cg.decl->type)) {
                    Err(DiagCode::ConstantRequired, e.loc, "const global '" + e.name + "' is not an integer, so it cannot be used in an array size");
                    cg.state = ConstState::Failed;
                    return false;
                }
                cg.state = ConstState::Active;
                int64_t v = 0;
                ++constInitDepth_;
                const bool ok = EvalConstInt(*cg.decl->init, v);
                --constInitDepth_;
                if (cg.state == ConstState::Failed) return false;   // a cycle was reported while evaluating
                if (!ok) { cg.state = ConstState::Failed; return false; }
                cg.state = ConstState::Done;
                cg.value = v;
                out = v;
                return true;
            }
            case EK::Unary: {
                int64_t v = 0;
                if (!e.a || !EvalConstInt(*e.a, v)) return false;
                switch (e.op) {
                    case Tok::Plus: out = v; return true;
                    case Tok::Minus:
                        if (v == std::numeric_limits<int64_t>::min()) { Err(DiagCode::ConstantOutOfRange, e.loc, "constant overflow in array size"); return false; }
                        out = -v;
                        return true;
                    case Tok::Tilde: out = ~v; return true;
                    case Tok::Bang: out = v == 0 ? 1 : 0; return true;
                    default: break;
                }
                Err(DiagCode::ConstantRequired, e.loc, "this operator is not allowed in an array size");
                return false;
            }
            case EK::Ternary: {
                int64_t c = 0, v = 0;
                if (!e.a || !EvalConstInt(*e.a, c)) return false;
                if (!EvalConstInt(c != 0 ? *e.b : *e.c, v)) return false;
                out = v;
                return true;
            }
            case EK::Binary: {
                int64_t l = 0, r = 0;
                if (!e.a || !e.b) return false;
                if (e.op == Tok::AndAnd || e.op == Tok::OrOr) {   // short-circuit like the language
                    if (!EvalConstInt(*e.a, l)) return false;
                    if (e.op == Tok::AndAnd && l == 0) { out = 0; return true; }
                    if (e.op == Tok::OrOr && l != 0) { out = 1; return true; }
                    if (!EvalConstInt(*e.b, r)) return false;
                    out = r != 0 ? 1 : 0;
                    return true;
                }
                if (!EvalConstInt(*e.a, l) || !EvalConstInt(*e.b, r)) return false;
                constexpr int64_t kMax = std::numeric_limits<int64_t>::max();
                constexpr int64_t kMin = std::numeric_limits<int64_t>::min();
                bool overflow = false;
                int64_t res = 0;
                switch (e.op) {
                    case Tok::Plus: overflow = AddOv64(l, r, res); break;
                    case Tok::Minus: overflow = SubOv64(l, r, res); break;
                    case Tok::Star: overflow = MulOv64(l, r, res); break;
                    case Tok::Slash:
                    case Tok::Percent:
                        if (r == 0) { Err(DiagCode::ConstantRequired, e.loc, "division by zero in an array size"); return false; }
                        if (l == kMin && r == -1) { overflow = true; break; }
                        res = e.op == Tok::Slash ? l / r : l % r;
                        break;
                    case Tok::Shl:
                        if (r < 0 || r > 62 || l < 0) { Err(DiagCode::ConstantRequired, e.loc, "invalid shift in an array size"); return false; }
                        overflow = l > (kMax >> r);
                        if (!overflow) res = l << r;
                        break;
                    case Tok::Shr:
                        if (r < 0 || r > 63) { Err(DiagCode::ConstantRequired, e.loc, "invalid shift in an array size"); return false; }
                        res = l >> r;
                        break;
                    case Tok::Amp: res = l & r; break;
                    case Tok::Pipe: res = l | r; break;
                    case Tok::Caret: res = l ^ r; break;
                    case Tok::EqEq: res = l == r; break;
                    case Tok::NotEq: res = l != r; break;
                    case Tok::Less: res = l < r; break;
                    case Tok::Greater: res = l > r; break;
                    case Tok::LessEq: res = l <= r; break;
                    case Tok::GreaterEq: res = l >= r; break;
                    default:
                        Err(DiagCode::ConstantRequired, e.loc, "this operator is not allowed in an array size");
                        return false;
                }
                if (overflow) { Err(DiagCode::ConstantOutOfRange, e.loc, "constant overflow in array size"); return false; }
                out = res;
                return true;
            }
            default:
                Err(DiagCode::ConstantRequired, e.loc, "an array size must be an integer literal, an integer 'const' global or an expression of those");
                return false;
        }
    }

    TypeId ResolveType(TypeSyntax& ts, bool allowVoid) {
        TypeId base = ResolveBaseType(ts, allowVoid);
        if (base == tid::Error) return base;
        if (ts.isDynArray) {
            if (!ts.dims.empty()) { Err(DiagCode::NotYetSupported, ts.loc, "arrays of dynamic arrays (or mixing 'T[]' with 'name[N]') are not supported"); return tid::Error; }
            if (base == tid::Void || K(base) == TypeKind::Task || K(base) == TypeKind::DynArray || types_.IsSpan(base) || types_.Slots(base) > kMaxDynElemSlots) {
                Err(DiagCode::InvalidDeclaration, ts.loc, "'" + TN(base) + "[]' is not a valid array type");
                return tid::Error;
            }
            return types_.DynArrayOf(base);
        }
        if (ts.dims.empty()) return base;
        if (base == tid::Void || K(base) == TypeKind::Task || types_.IsSpan(base)) {
            Err(DiagCode::InvalidDeclaration, ts.loc, "arrays of '" + TN(base) + "' are not supported");
            return tid::Error;
        }
        TypeId t = base;
        // name[d1][d2] is an array of d1 elements, each an array of d2 elements.
        for (size_t i = ts.dims.size(); i-- > 0;) {
            uint64_t n = ts.dims[i];
            if (i < ts.dimExprs.size() && ts.dimExprs[i]) {
                int64_t v = 0;
                if (!EvalConstInt(*ts.dimExprs[i], v)) return tid::Error;
                if (v < 1) { Err(DiagCode::InvalidDeclaration, ts.dimLocs[i], "array size must be at least 1 (it is " + std::to_string(v) + ")"); return tid::Error; }
                n = static_cast<uint64_t>(v);
            }
            if (n == 0) { Err(DiagCode::InvalidDeclaration, ts.dimLocs[i], "array size must be at least 1"); return tid::Error; }
            if (n > kMaxArraySlots || n * types_.Slots(t) > kMaxArraySlots) {
                Err(DiagCode::InvalidDeclaration, ts.dimLocs[i], "array is too large (limit is " + std::to_string(kMaxArraySlots) + " 8-byte slots)");
                return tid::Error;
            }
            t = types_.ArrayOf(t, static_cast<uint32_t>(n));
        }
        return t;
    }

    bool ValidPayload(TypeSyntax& ts, TypeId t, bool allowVoid, const char* what) {
        if (t == tid::Error) return false;
        if ((t == tid::Void && !allowVoid) || K(t) == TypeKind::Task || K(t) == TypeKind::DynArray || types_.IsSpan(t)) {
            Err(DiagCode::InvalidDeclaration, ts.loc, std::string(what) + " cannot be '" + TN(t) + "'");
            return false;
        }
        return true;
    }

    TypeId ResolveVariantType(TypeSyntax& ts) {
        const bool isOpt = ts.name == "Option";
        if (ts.args.size() != (isOpt ? 1u : 2u)) {
            Err(DiagCode::UnknownType, ts.loc, isOpt ? "Option requires exactly one type argument, e.g. Option<int32>"
                                                     : "Result requires two type arguments, e.g. Result<int32, ErrorCode> (use void for no value)");
            return tid::Error;
        }
        TypeId t = ResolveType(ts.args[0], !isOpt);
        if (!ValidPayload(ts.args[0], t, !isOpt, isOpt ? "an Option payload" : "a Result value")) return tid::Error;
        TypeId e = tid::Void;
        if (!isOpt) {
            e = ResolveType(ts.args[1], false);
            if (!ValidPayload(ts.args[1], e, false, "a Result error")) return tid::Error;
        }
        return MakeVariant(isOpt, t, e);
    }

    // The synthesised struct type behind Option<t> (isOpt) or Result<t, e>; interned by its canonical name.
    TypeId MakeVariant(bool isOpt, TypeId t, TypeId e) {
        const std::string name = isOpt ? "Option<" + TN(t) + ">" : "Result<" + TN(t) + ", " + TN(e) + ">";
        TypeId existing = types_.Find(name);
        if (existing != tid::Error) return existing;
        std::vector<StructField> fields;
        StructField f;
        f.name = isOpt ? "$has" : "$ok"; f.type = tid::Bool; fields.push_back(f);
        if (t != tid::Void) { f.name = "$value"; f.type = t; fields.push_back(f); }
        if (!isOpt) { f.name = "$error"; f.type = e; fields.push_back(f); }
        TypeId id = types_.AddStruct(name, std::move(fields));
        VariantInfo vi;
        vi.kind = isOpt ? 1 : 2; vi.t = t; vi.e = e;
        const TypeDesc& d = types_.Get(id);
        for (const auto& fd : d.fields) {
            if (fd.name == "$value") vi.valueSlot = fd.slot;
            if (fd.name == "$error") vi.errorSlot = fd.slot;
        }
        variants_[id] = vi;
        return id;
    }

    // `Entity<Door>`: a member of a registered handle family (the argument names the member; `Entity<Entity>` is the root).
    TypeId ResolveFamilyType(const TypeSyntax& ts) {
        const std::vector<const HandleTypeInfo*> members = reg_.FamilyMembers(ts.name);
        if (ts.args.size() != 1 || !ts.args[0].args.empty() || ts.args[0].isDynArray || !ts.args[0].dims.empty() || ts.args[0].isRef) {
            Err(DiagCode::UnknownType, ts.loc, "'" + ts.name + "' takes exactly one member name, e.g. " + ts.name + "<" + (members.size() > 1 ? members[1]->member : std::string("Name")) + ">");
            return tid::Error;
        }
        const std::string& m = ts.args[0].name;
        const std::string full = m == ts.name ? ts.name : ts.name + "<" + m + ">";
        const TypeId t = types_.Find(full);
        if (t == tid::Error || K(t) != TypeKind::Handle) {
            std::string avail;
            for (const HandleTypeInfo* h : members) if (!h->member.empty()) avail += (avail.empty() ? "" : ", ") + h->member;
            Err(DiagCode::UnknownType, ts.args[0].loc, "'" + m + "' is not a member of the handle family '" + ts.name + "'" + (avail.empty() ? std::string() : "; members: " + avail));
            return tid::Error;
        }
        return t;
    }

    // Number of base steps from `derived` up to `base` (0 when equal); -1 when `base` is not in the chain.
    int HandleDistance(TypeId base, TypeId derived) const {
        int d = 0;
        for (TypeId t = derived; t != tid::Error && d < 64; t = types_.Get(t).base, ++d) if (t == base) return d;
        return -1;
    }

    TypeId ResolveBaseType(TypeSyntax& ts, bool allowVoid) {
        if (!ts.valid) return tid::Error;
        if ((ts.name == "Option" || ts.name == "Result") && !ts.isRef) return ResolveVariantType(ts);
        if (ts.name == "RaceResult" && !ts.isRef) {
            if (ts.args.size() < 2 || ts.args.size() > 8) { Err(DiagCode::UnknownType, ts.loc, "RaceResult takes between 2 and 8 type arguments, one per race branch (void for a branch without a value)"); return tid::Error; }
            std::vector<TypeId> ch;
            for (auto& a : ts.args) {
                TypeId t = ResolveType(a, true);
                if (t == tid::Error) return tid::Error;
                if (K(t) == TypeKind::Task || K(t) == TypeKind::DynArray || types_.IsSpan(t)) { Err(DiagCode::InvalidDeclaration, a.loc, "a race branch cannot produce '" + TN(t) + "'"); return tid::Error; }
                ch.push_back(t);
            }
            return RaceOf(ch);
        }
        if (ts.name == "Map" && !ts.isRef && !ts.args.empty()) {   // DesignAdditions AR
            if (ts.args.size() != 2) { Err(DiagCode::UnknownType, ts.loc, "Map requires two type arguments, e.g. Map<string, int32>"); return tid::Error; }
            const TypeId key = ResolveType(ts.args[0], false);
            const TypeId val = ResolveType(ts.args[1], false);
            if (key == tid::Error || val == tid::Error) return tid::Error;
            const TypeKind kk = K(key);
            if (!(kk == TypeKind::Int || kk == TypeKind::UInt || kk == TypeKind::Bool || kk == TypeKind::Enum || kk == TypeKind::String || kk == TypeKind::Handle)) {
                Err(DiagCode::InvalidDeclaration, ts.args[0].loc, "'" + TN(key) + "' cannot be a map key; keys are integers, bool, enums, strings or handles");
                return tid::Error;
            }
            if (!ValidPayload(ts.args[1], val, false, "a map value")) return tid::Error;
            if (types_.Slots(val) + 1 > kMaxDynElemSlots) { Err(DiagCode::InvalidDeclaration, ts.loc, "'" + TN(val) + "' is too large to be a map value"); return tid::Error; }
            return types_.MapOf(key, val);
        }
        if ((ts.name == "Span" || ts.name == "ReadOnlySpan") && !ts.isRef) {
            if (ts.args.size() != 1) { Err(DiagCode::UnknownType, ts.loc, ts.name + " requires exactly one type argument, e.g. " + ts.name + "<int32>"); return tid::Error; }
            TypeId el = ResolveType(ts.args[0], false);
            if (!ValidPayload(ts.args[0], el, false, "a span element")) return tid::Error;
            if (types_.Slots(el) > kMaxDynElemSlots) { Err(DiagCode::InvalidDeclaration, ts.loc, "'" + TN(el) + "' is too large to be a span element"); return tid::Error; }
            return SpanOf(el, ts.name == "ReadOnlySpan");
        }
        if (ts.name == "$tuple" && !ts.isRef) {
            std::vector<TypeId> el;
            if (ts.args.size() > 8) { Err(DiagCode::InvalidDeclaration, ts.loc, "a tuple can have at most 8 elements; use a struct"); return tid::Error; }
            for (auto& a : ts.args) {
                TypeId t = ResolveType(a, false);
                if (!ValidPayload(a, t, false, "a tuple element")) return tid::Error;
                el.push_back(t);
            }
            return TupleOf(el);
        }
        if (ts.isRef) { Err(DiagCode::InvalidDeclaration, ts.loc, "references ('&') are only allowed as function parameter types"); return tid::Error; }
        TypeId t = tid::Error;
        if (ts.name == "Task") {
            if (ts.args.size() != 1) { Err(DiagCode::UnknownType, ts.loc, "Task requires exactly one type argument, e.g. Task<int32>"); return tid::Error; }
            TypeId elem = ResolveType(ts.args[0], true);
            if (elem == tid::Error) return tid::Error;
            if (K(elem) == TypeKind::Task) { Err(DiagCode::UnknownType, ts.loc, "nested Task types are not supported"); return tid::Error; }
            if (types_.IsSpan(elem)) { Err(DiagCode::InvalidDeclaration, ts.loc, "a Task cannot produce a span (it would outlive the array it views)"); return tid::Error; }
            return types_.TaskOf(elem);
        }
        if (!ts.args.empty()) {
            if (!reg_.FamilyMembers(ts.name).empty()) return ResolveFamilyType(ts);
            Err(DiagCode::UnknownType, ts.loc, "type '" + ts.name + "' does not take type arguments");
            return tid::Error;
        }
        t = types_.Find(ts.name);
        if (t == tid::Error) {
            Err(DiagCode::UnknownType, ts.loc, "unknown type '" + ts.name + "'");
            return tid::Error;
        }
        if (t == tid::Void && !allowVoid) { Err(DiagCode::UnknownType, ts.loc, "'void' is not a value type"); return tid::Error; }
        return t;
    }

    // ---- setup ----------------------------------------------------------------------
    void SetupHandles() {
        for (const auto& h : reg_.handles) {
            TypeId existing = types_.Find(h.name);
            if (existing != tid::Error && K(existing) != TypeKind::Handle) {
                Err(DiagCode::NativeTypeUnknown, SourceLoc(), "native handle type '" + h.name + "' conflicts with a built-in type name");
                continue;
            }
            TypeId id = types_.AddHandle(h.name);
            types_.types[id].persistable = h.persistable || (h.toStable && h.fromStable);
            types_.types[id].sendable = h.sendable;
        }
        for (const auto& h : reg_.handles) {   // static base chains (a second pass: a base may be registered after its derived type)
            if (h.base.empty()) continue;
            const TypeId id = types_.Find(h.name), base = types_.Find(h.base);
            if (id == tid::Error || K(id) != TypeKind::Handle) continue;
            if (base == tid::Error || K(base) != TypeKind::Handle) {
                Err(DiagCode::NativeTypeUnknown, SourceLoc(), "handle type '" + h.name + "' has the unregistered base type '" + h.base + "'");
                continue;
            }
            types_.types[id].base = base;
        }
        for (const auto& h : reg_.handles) {   // reject cycles
            TypeId id = types_.Find(h.name);
            if (id == tid::Error) continue;
            TypeId cur = id;
            int guard = 0;
            while (cur != tid::Error && ++guard < 64) cur = types_.Get(cur).base;
            if (guard >= 64) { Err(DiagCode::NativeTypeUnknown, SourceLoc(), "the base chain of handle type '" + h.name + "' is cyclic"); types_.types[id].base = tid::Error; }
        }
    }

    // Host structs (Engine::RegisterStruct) exist as script structs before the script's own declarations are seen; a script
    // `struct vec3 { float x, y, z; }` of the same layout is the same type (see DeclareStructs).
    void SetupNativeStructsAndEnums() {
        for (const auto& e : reg_.enums) {
            if (types_.Find(e.name) != tid::Error) { Err(DiagCode::NativeTypeUnknown, SourceLoc(), "native enum '" + e.name + "' conflicts with another type of the same name"); continue; }
            const TypeId under = types_.Find(e.underlying);
            if (under == tid::Error || !types_.IsInteger(under)) { Err(DiagCode::NativeTypeUnknown, SourceLoc(), "native enum '" + e.name + "' has the invalid underlying type '" + e.underlying + "'"); continue; }
            const TypeId id = types_.AddEnum(e.name, under, e.flags, e.enumerators);
            nativeEnums_.insert(id);
        }
        for (const auto& st : reg_.structs) {
            if (types_.Find(st.name) != tid::Error) { Err(DiagCode::NativeTypeUnknown, SourceLoc(), "native struct '" + st.name + "' conflicts with another type of the same name"); continue; }
            std::vector<StructField> fields;
            bool ok = true;
            for (const auto& f : st.fields) {
                const TypeId ft = ResolveNativeTypeName(f.type);
                if (ft == tid::Error || ft == tid::Void) { Err(DiagCode::NativeTypeUnknown, SourceLoc(), "field '" + f.name + "' of native struct '" + st.name + "' has the unregistered type '" + f.type + "'"); ok = false; break; }
                StructField sf;
                sf.name = f.name;
                sf.type = ft;
                fields.push_back(std::move(sf));
            }
            if (!ok || fields.empty()) continue;
            nativeStructs_.insert(types_.AddStruct(st.name, std::move(fields)));
        }
    }
    std::set<TypeId> nativeStructs_, nativeEnums_;

    static std::vector<std::string> SplitTopLevel(const std::string& s, char sep) {
        std::vector<std::string> out;
        int depth = 0;
        std::string cur;
        auto trim = [](const std::string& x) { size_t a = 0, b = x.size(); while (a < b && x[a] == ' ') ++a; while (b > a && x[b - 1] == ' ') --b; return x.substr(a, b - a); };
        for (char c : s) {
            if (c == '<' || c == '(' || c == '[') ++depth;
            else if (c == '>' || c == ')' || c == ']') --depth;
            if (c == sep && depth == 0) { out.push_back(trim(cur)); cur.clear(); continue; }
            cur += c;
        }
        out.push_back(trim(cur));
        return out;
    }

    // Canonical type names a host registers: built-in / handle / struct / enum names, "T[]" (a dynamic array of numbers, bool, strings,
    // enums or handles: one slot per element, passed as a borrowed handle and returned as a new array), "Option<X>" / "Result<X, E>" /
    // "(A, B)" over any of those including structs (a native result or argument), and "callback<sig|sig>" for callback parameters.
    TypeId ResolveNativeTypeName(const std::string& n) {
        if (n.rfind("callback<", 0) == 0 && n.back() == '>') return types_.AddCallback();
        if (n.size() > 2 && n.compare(n.size() - 2, 2, "[]") == 0) {
            const TypeId e = ResolveNativeTypeName(n.substr(0, n.size() - 2));
            if (e == tid::Error || e == tid::Void) return tid::Error;
            const TypeKind k = K(e);
            const bool scalar = k == TypeKind::Bool || k == TypeKind::Int || k == TypeKind::UInt || k == TypeKind::Float || k == TypeKind::String || k == TypeKind::Enum || k == TypeKind::Handle;
            return scalar ? types_.DynArrayOf(e) : tid::Error;
        }
        auto payload = [&](const std::string& s, bool allowVoid) -> TypeId {
            if (s == "void") return allowVoid ? tid::Void : tid::Error;
            TypeId t = ResolveNativeTypeName(s);
            if (t == tid::Error || t == tid::Void) return tid::Error;
            const TypeKind k = K(t);
            return (k == TypeKind::Task || k == TypeKind::DynArray || k == TypeKind::Callback || types_.IsSpan(t)) ? tid::Error : t;
        };
        if (n.size() > 8 && n.rfind("Option<", 0) == 0 && n.back() == '>') {
            const TypeId t = payload(n.substr(7, n.size() - 8), false);
            return t == tid::Error ? tid::Error : MakeVariant(true, t, tid::Void);
        }
        if (n.size() > 9 && n.rfind("Result<", 0) == 0 && n.back() == '>') {
            const std::vector<std::string> parts = SplitTopLevel(n.substr(7, n.size() - 8), ',');
            if (parts.size() != 2) return tid::Error;
            const TypeId t = payload(parts[0], true);
            const TypeId e = payload(parts[1], false);
            if ((t == tid::Error && parts[0] != "void") || e == tid::Error) return tid::Error;
            return MakeVariant(false, t, e);
        }
        if (n.size() > 2 && n.front() == '(' && n.back() == ')') {
            std::vector<TypeId> el;
            for (const std::string& part : SplitTopLevel(n.substr(1, n.size() - 2), ',')) {
                const TypeId t = payload(part, false);
                if (t == tid::Error) return tid::Error;
                el.push_back(t);
            }
            if (el.size() < 2 || el.size() > 8) return tid::Error;
            return TupleOf(el);
        }
        return types_.Find(n);
    }

    void SetupNatives() {
        nativeSigs_.resize(reg_.natives.size());
        for (size_t i = 0; i < reg_.natives.size(); ++i) {
            const NativeFunction& nf = reg_.natives[i];
            NativeSig& sig = nativeSigs_[i];
            sig.fn = &nf;
            bool ok = true;
            sig.callbacks.assign(nf.paramTypes.size(), std::vector<CallbackSig>());
            for (size_t pi = 0; pi < nf.paramTypes.size(); ++pi) {
                const std::string& pn = nf.paramTypes[pi];
                TypeId t = ResolveNativeTypeName(pn);
                if (t == tid::Error || t == tid::Void) {
                    // Not an error of every compile: only a script that calls this native is affected (it is told why), and
                    // Engine::ValidateRegistry reports it once.
                    sig.why = pn == "callback"
                        ? "native function '" + nf.name + "' takes a callback but declares no accepted handler signatures (NativeDecl::Callback)"
                        : "native function '" + nf.name + "' uses unregistered type '" + pn + "'";
                    ok = false;
                    break;
                }
                if (K(t) == TypeKind::Callback) ParseCallbackTypeName(pn, sig.callbacks[pi]);
                sig.params.push_back(t);
            }
            TypeId r = ResolveNativeTypeName(nf.retType);
            if (ok && r == tid::Error) {
                sig.why = "native function '" + nf.name + "' returns unregistered type '" + nf.retType + "'";
                ok = false;
            }
            sig.ret = r;
            sig.ok = ok;
            sig.names = nf.paramNames;
            sig.names.resize(nf.paramTypes.size());
            sig.defaults.assign(nf.paramTypes.size(), nullptr);
            sig.minArgs = 0;
            for (size_t pi = 0; pi < nf.paramTypes.size(); ++pi)
                if (pi >= nf.paramDefaults.size() || nf.paramDefaults[pi].empty()) sig.minArgs = pi + 1;   // the last required parameter ends the required prefix
            if (ok) nativesByName_[nf.name].push_back(static_cast<int32_t>(i));
            else excludedByName_[nf.name].push_back(sig.why);
        }
    }


    int32_t UseNative(int32_t sigIndex) {
        NativeSig& s = nativeSigs_[static_cast<size_t>(sigIndex)];
        if (s.refIndex >= 0) return s.refIndex;
        auto it = out_.nativeIndex.find(s.fn->signature);
        if (it != out_.nativeIndex.end()) { s.refIndex = it->second; return s.refIndex; }
        NativeRef r;
        r.name = s.fn->name;
        r.signature = s.fn->signature;
        r.async = s.fn->async != nullptr;
        out_.natives.push_back(r);
        out_.nativeFns.push_back(s.fn);
        s.refIndex = static_cast<int32_t>(out_.natives.size() - 1);
        out_.nativeIndex[r.signature] = s.refIndex;
        return s.refIndex;
    }

    void DeclareNativeStructs() {
        for (auto& d : unit_.natives) {
            if (!reg_.FindHandle(d->name))
                Err(DiagCode::NativeTypeUnknown, d->loc, "native type '" + d->name + "' is not registered by the engine");
        }
    }

    // ---- structs --------------------------------------------------------------------------
    // Structs are declared in source order; a field may only use a struct declared before it, which rules out
    // recursive layouts. Values are flattened into consecutive 8-byte slots (see TypeDesc::slots).
    // A script struct with the name of a registered host struct (Engine::RegisterStruct) must have the same fields in the same order;
    // it then is that type (so `struct vec3` of <math/vector> and the host's vec3 are one type).
    void MergeNativeStruct(StructDecl& sd, TypeId native) {
        const TypeDesc nd = types_.Get(native);   // copied: resolving field types may add types
        bool same = sd.fields.size() == nd.fields.size();
        for (size_t i = 0; i < sd.fields.size(); ++i) {
            const TypeId ft = ResolveType(sd.fields[i].type, false);
            if (ft == tid::Error) return;
            if (same && (nd.fields[i].name != sd.fields[i].name || nd.fields[i].type != ft)) same = false;
        }
        if (!same) {
            std::string have;
            for (const auto& f : nd.fields) have += (have.empty() ? "" : ", ") + TN(f.type) + " " + f.name;
            Err(DiagCode::Redefinition, sd.loc, "struct '" + sd.name + "' differs from the struct of the same name registered by the host", {"the host's struct is { " + have + " }"});
        }
    }

    void DeclareStructs() {
        for (auto& sd : unit_.structs) {
            if (const TypeId pre = types_.Find(sd->name); pre != tid::Error && nativeStructs_.count(pre)) { MergeNativeStruct(*sd, pre); continue; }
            if (types_.Find(sd->name) != tid::Error || sd->name == "Task" || sd->name == "Option" || sd->name == "Result") {
                Err(DiagCode::Redefinition, sd->loc, "type '" + sd->name + "' is already defined");
                continue;
            }
            std::vector<StructField> fields;
            std::set<std::string> names;
            bool ok = true;
            if (sd->fields.empty()) { Err(DiagCode::InvalidDeclaration, sd->loc, "struct '" + sd->name + "' must have at least one field"); continue; }
            for (auto& fd : sd->fields) {
                TypeId ft = ResolveType(fd.type, false);
                if (ft == tid::Error) { ok = false; continue; }
                if (K(ft) == TypeKind::Task) { Err(DiagCode::InvalidDeclaration, fd.loc, "struct fields cannot have a Task type"); ok = false; continue; }
                if (types_.IsSpan(ft)) { Err(DiagCode::InvalidDeclaration, fd.loc, "struct fields cannot be spans; a span is a short-lived view of a local array"); ok = false; continue; }
                if (K(ft) == TypeKind::DynArray) { Err(DiagCode::NotYetSupported, fd.loc, "dynamic array struct fields are not supported yet in this version of rscript"); ok = false; continue; }
                if (!names.insert(fd.name).second) { Err(DiagCode::Redefinition, fd.loc, "duplicate field '" + fd.name + "' in struct '" + sd->name + "'"); ok = false; continue; }
                StructField f;
                f.name = fd.name;
                f.type = ft;
                fields.push_back(std::move(f));
            }
            if (!ok) continue;
            types_.AddStruct(sd->name, std::move(fields));
        }
    }

    // ---- enums ----------------------------------------------------------------------------
    void DeclareEnums() {
        for (auto& ed : unit_.enums) {
            if (types_.Find(ed->name) != tid::Error) {
                Err(DiagCode::Redefinition, ed->loc, "type '" + ed->name + "' is already defined");
                continue;
            }
            TypeId under = tid::I32;
            if (ed->underlying.valid) {
                TypeId u = ResolveType(ed->underlying, false);
                if (u == tid::Error) continue;
                if (!types_.IsInteger(u)) {
                    Err(DiagCode::InvalidDeclaration, ed->underlying.loc, "an enum's underlying type must be an integer type");
                    continue;
                }
                under = u;
            }
            std::vector<EnumValue> vals;
            curEnumValues_ = &vals;
            std::set<std::string> names;
            int64_t next = 0;
            bool nextValid = true;
            for (auto& m : ed->members) {
                if (!names.insert(m.name).second) {
                    Err(DiagCode::Redefinition, m.loc, "enumerator '" + m.name + "' is already defined in '" + ed->name + "'");
                    continue;
                }
                int64_t v = next;
                if (m.value) {
                    Check(m.value);
                    if (m.value->kind == EK::IntLit && (m.value->type == tid::IntLit || types_.IsInteger(m.value->type))) {
                        v = m.value->constValue;
                    } else if (m.value->type != tid::Error) {
                        Err(DiagCode::ConstantRequired, m.value->loc, "enumerator value must be an integer constant expression");
                    }
                } else if (!nextValid) {
                    Err(DiagCode::ConstantOutOfRange, m.loc, "enumerator '" + m.name + "' overflows the underlying type");
                }
                if (!Fits(under, v)) {
                    Err(DiagCode::ConstantOutOfRange, m.loc, "value " + std::to_string(v) + " of enumerator '" + m.name + "' does not fit in " + TN(under));
                    v = 0;
                }
                vals.push_back({m.name, v});
                nextValid = (v != std::numeric_limits<int64_t>::max());
                next = nextValid ? v + 1 : v;
            }
            curEnumValues_ = nullptr;
            types_.AddEnum(ed->name, under, ed->flags, std::move(vals));
        }
    }

    // ---- globals ------------------------------------------------------------------------------
    bool NumberFromExpr(ExprP& e, double& out) {
        Check(e);
        if (e->kind == EK::IntLit) { out = static_cast<double>(e->constValue); return true; }
        if (e->kind == EK::FloatLit) { out = e->fval; return true; }
        if (e->type != tid::Error) Err(DiagCode::ConstantRequired, e->loc, "attribute argument must be a numeric literal");
        return false;
    }

    void DeclareGlobals() {
        for (auto& gd : unit_.globals) {
            GlobalSym gs;
            gs.decl = gd.get();
            gs.name = gd->name;
            if (globalByName_.count(gd->name)) {
                Err(DiagCode::Redefinition, gd->loc, "global '" + gd->name + "' is already defined");
                continue;
            }
            gs.type = ResolveType(gd->type, false);
            if (gs.type != tid::Error && types_.IsSpan(gs.type)) {
                Err(DiagCode::InvalidGlobal, gd->loc, "a global cannot be a span; a span is a short-lived view of an array");
                gs.type = tid::Error;
            }
            if (gd->isConst) gs.flags |= kGlobalConst | kGlobalTransient | kGlobalReadOnly;
            if (gd->transient) gs.flags |= kGlobalTransient;
            if (gd->isExtern && gs.type != tid::Error && types_.IsAggregate(gs.type)) {
                Err(DiagCode::InvalidGlobal, gd->loc, "an 'extern global' cannot have a struct or array type");
                continue;
            }
            if (gd->isExtern) {
                gs.flags |= kGlobalExtern | kGlobalTransient;
                if (gd->init) Err(DiagCode::InvalidGlobal, gd->loc, "an 'extern global' is bound by the engine and cannot have an initializer");
                if (gd->isConst) Err(DiagCode::InvalidGlobal, gd->loc, "'extern' and 'const' cannot be combined");
                const ExternGlobalInfo* ex = reg_.FindExtern(gd->name);
                if (!ex) {
                    Err(DiagCode::ExternGlobalMismatch, gd->loc, "extern global '" + gd->name + "' is not registered by the engine");
                } else if (gs.type != tid::Error && ex->type != TN(gs.type)) {
                    Err(DiagCode::ExternGlobalMismatch, gd->loc, "extern global '" + gd->name + "' is registered as '" + ex->type + "' but declared as '" + TN(gs.type) + "'");
                } else {
                    ExternRef er;
                    er.name = gd->name;
                    er.type = gs.type;
                    er.writable = static_cast<bool>(ex->write);
                    out_.externs.push_back(er);
                    gs.slot = static_cast<uint32_t>(out_.externs.size() - 1);
                    if (!er.writable) gs.flags |= kGlobalReadOnly;
                }
            } else {
                gs.slot = out_.numGlobalSlots;
                out_.numGlobalSlots += gs.type == tid::Error ? 1 : types_.Slots(gs.type);
                if (gd->isConst && !gd->init) Err(DiagCode::MissingInitializer, gd->loc, "const global '" + gd->name + "' requires an initializer");
                if (!(gs.flags & kGlobalTransient) && gs.type != tid::Error && !types_.IsPersistable(gs.type))
                    Err(DiagCode::NonPersistableGlobal, gd->loc,
                        "global '" + gd->name + "' of type '" + TN(gs.type) + "' cannot be persisted",
                        {"declare it 'transient global', or register a persistence adapter for the native type"});
            }
            for (auto& a : gd->attrs) {
                if (a.name == "Expose") {
                    gs.flags |= kGlobalExpose;
                    if (gd->isConst || gd->isExtern) Err(DiagCode::UnknownAttribute, a.loc, "[Expose] cannot be applied to a const or extern global");
                } else if (a.name == "ReadOnly") gs.flags |= kGlobalReadOnly;
                else if (a.name == "Hidden") gs.flags |= kGlobalHidden;
                else if (a.name == "Category" || a.name == "Tooltip") {
                    if (a.args.size() != 1 || a.args[0]->kind != EK::StringLit) {
                        Err(DiagCode::UnknownAttribute, a.loc, "[" + a.name + "] requires one string literal argument");
                    } else (a.name == "Category" ? gs.category : gs.tooltip) = a.args[0]->str;
                } else if (a.name == "Range") {
                    double lo = 0, hi = 0;
                    if (a.args.size() != 2 || !NumberFromExpr(a.args[0], lo) || !NumberFromExpr(a.args[1], hi)) {
                        Err(DiagCode::UnknownAttribute, a.loc, "[Range] requires two numeric literal arguments");
                    } else {
                        if (gs.type != tid::Error && !types_.IsNumeric(gs.type)) Err(DiagCode::UnknownAttribute, a.loc, "[Range] only applies to numeric globals");
                        if (lo > hi) Err(DiagCode::UnknownAttribute, a.loc, "[Range] minimum is greater than maximum");
                        gs.hasRange = true; gs.rangeMin = lo; gs.rangeMax = hi;
                    }
                }
                if (a.name != "Expose" && !a.args.empty() && a.name != "Category" && a.name != "Tooltip" && a.name != "Range")
                    Err(DiagCode::UnknownAttribute, a.loc, "[" + a.name + "] does not take arguments");
            }
            globalByName_[gs.name] = static_cast<int32_t>(out_.globals.size());
            out_.globals.push_back(std::move(gs));
        }
    }

    // ---- functions --------------------------------------------------------------------------------
    static bool SameParams(const std::vector<TypeId>& a, const std::vector<TypeId>& b) { return a == b; }

    void DeclareFunctions() {
        for (auto& fd : unit_.functions) {
            FuncSym fs;
            fs.name = fd->name;
            fs.decl = fd.get();
            if (fd->pure) fs.flags |= kFnPure;
            if (fd->deterministic) fs.flags |= kFnDeterministic;
            if (fd->coroutine) fs.flags |= kFnCoroutine;
            if (fd->async) fs.flags |= kFnAsync;
            if (fd->safe) fs.flags |= kFnSafe;
            if (fd->suspend) fs.flags |= kFnSuspend;
            bool ok = true;
            std::set<std::string> pnames;
            for (auto& p : fd->params) {
                uint8_t rk = 0;
                if (p.type.isRef) { rk = p.type.isConst ? 1 : 2; p.type.isRef = false; }
                TypeId t = ResolveType(p.type, false);
                if (t == tid::Error) ok = false;
                if (rk != 0 && t != tid::Error) {
                    if (fd->coroutine) { Err(DiagCode::InvalidDeclaration, p.loc, "a coroutine cannot take reference parameters (a reference cannot live across a suspension)"); ok = false; }
                    else if (K(t) == TypeKind::Task || K(t) == TypeKind::Handle) { Err(DiagCode::InvalidDeclaration, p.loc, "'" + TN(t) + "' cannot be passed by reference"); ok = false; }
                }
                if (!pnames.insert(p.name).second) { Err(DiagCode::Redefinition, p.loc, "duplicate parameter name '" + p.name + "'"); ok = false; }
                fs.params.push_back(t);
                fs.paramRef.push_back(rk);
                fs.defaultSrc.push_back(p.defaultValue ? &p : nullptr);
            }
            fs.minArgs = fs.params.size();
            fs.ret = ResolveType(fd->ret, true);
            if (fs.ret == tid::Error) ok = false;
            if (!ok) continue;
            if (fd->name.rfind("operator", 0) == 0) {
                const std::string op = fd->name.substr(8);
                size_t np = fs.params.size();
                bool structOperand = false;
                for (TypeId t : fs.params) if (K(t) == TypeKind::Struct) structOperand = true;
                bool unaryOnly = (op == "!" || op == "~");
                bool either = (op == "-" || op == "+");
                bool arityOk = unaryOnly ? np == 1 : (either ? (np == 1 || np == 2) : np == 2);
                if (!arityOk) { Err(DiagCode::InvalidDeclaration, fd->loc, "'" + fd->name + "' has the wrong number of parameters"); continue; }
                if (!structOperand) { Err(DiagCode::InvalidDeclaration, fd->loc, "'" + fd->name + "' must have at least one struct operand; built-in operators cannot be redefined"); continue; }
                if (fs.flags & kFnCoroutine) { Err(DiagCode::InvalidDeclaration, fd->loc, "operators cannot be coroutines"); continue; }
            } else if (types_.Find(fd->name) != tid::Error) {
                Err(DiagCode::Redefinition, fd->loc, "function '" + fd->name + "' conflicts with a type of the same name");
                continue;
            }
            if ((fs.flags & kFnSafe)) {
                for (size_t i = 0; i < fs.params.size(); ++i)
                    if (!types_.IsSendable(fs.params[i]))
                        Err(DiagCode::WorkerUnsafe, fd->params[i].loc, "parameter '" + fd->params[i].name + "' of an 'async safe' coroutine has non-sendable type '" + TN(fs.params[i]) + "'");
                if (fs.ret != tid::Void && !types_.IsSendable(fs.ret))
                    Err(DiagCode::WorkerUnsafe, fd->ret.loc, "return type '" + TN(fs.ret) + "' of an 'async safe' coroutine is not sendable");
            }
            std::vector<std::string> pn;
            for (size_t i = 0; i < fs.params.size(); ++i) pn.push_back(TN(fs.params[i]) + (fs.paramRef[i] == 2 ? "&" : fs.paramRef[i] == 1 ? " const&" : ""));
            std::string retName = (fs.flags & kFnCoroutine) ? "Task<" + TN(fs.ret) + ">" : TN(fs.ret);
            fs.stableId = CanonicalSignature(fs.name, pn, retName);
            fs.defined = fd->body != nullptr;
            for (size_t i = 0; i < fd->params.size(); ++i) {
                LocalSym ls;
                ls.name = fd->params[i].name;
                ls.type = fs.params[i];
                ls.isParam = true;
                ls.refKind = fs.paramRef[i];
                ls.isConst = fs.paramRef[i] == 1;
                fs.locals.push_back(ls);
            }

            // overload / redefinition handling
            bool merged = false;
            auto it = funcsByName_.find(fs.name);
            if (it != funcsByName_.end()) {
                for (int32_t idx : it->second) {
                    FuncSym& other = out_.funcs[static_cast<size_t>(idx)];
                    if (!SameParams(other.params, fs.params)) continue;
                    if (other.stableId != fs.stableId || other.flags != fs.flags) {
                        Err(DiagCode::Redefinition, fd->loc, "conflicting declaration of '" + fs.name + "'", {"previous declaration has signature " + other.stableId});
                    } else if (other.defined && fs.defined) {
                        Err(DiagCode::Redefinition, fd->loc, "function '" + fs.stableId + "' is already defined");
                    } else if (fs.defined) {
                        other.decl = fd.get();
                        other.defined = true;
                        other.locals = fs.locals;
                    }
                    if (other.stableId == fs.stableId) {   // a default may be given on the prototype or on the definition, not on both
                        for (size_t i = 0; i < fs.defaultSrc.size() && i < other.defaultSrc.size(); ++i) {
                            if (!fs.defaultSrc[i]) continue;
                            if (other.defaultSrc[i]) Err(DiagCode::Redefinition, fs.defaultSrc[i]->loc, "default value of parameter '" + fs.defaultSrc[i]->name + "' is already given in an earlier declaration of '" + fs.name + "'");
                            else other.defaultSrc[i] = fs.defaultSrc[i];
                        }
                    }
                    merged = true;
                    break;
                }
            }
            if (merged) continue;
            auto nit = nativesByName_.find(fs.name);
            if (nit != nativesByName_.end()) {
                for (int32_t ni : nit->second) {
                    if (nativeSigs_[static_cast<size_t>(ni)].params == fs.params)
                        Err(DiagCode::Redefinition, fd->loc, "function '" + fs.stableId + "' conflicts with a native function of the same name and parameters");
                }
            }
            funcsByName_[fs.name].push_back(static_cast<int32_t>(out_.funcs.size()));
            out_.funcs.push_back(std::move(fs));
        }
        for (const auto& f : out_.funcs)
            if (!f.defined) Err(DiagCode::InvalidDeclaration, f.decl->loc, "function '" + f.stableId + "' is declared but never defined");
    }

    // ---- default arguments (DesignAdditions AK) -------------------------------------------------------------------------
    // A default is a constant expression (literals, enum values, struct constructors, and unary / binary / ternary / cast over
    // those). It is checked once, here, in a context without locals or globals, converted to the parameter type, and then deep
    // copied into every call that leaves the argument out, so it can neither see the caller's variables nor change meaning.
    static ExprP CloneChecked(const Expr& e) {
        ExprP c = std::make_unique<Expr>();
        c->kind = e.kind; c->loc = e.loc; c->op = e.op; c->postfix = e.postfix; c->isMethod = e.isMethod;
        c->name = e.name; c->str = e.str; c->ival = e.ival; c->fval = e.fval; c->f32val = e.f32val; c->litFlags = e.litFlags; c->bval = e.bval;
        if (e.a) c->a = CloneChecked(*e.a);
        if (e.b) c->b = CloneChecked(*e.b);
        if (e.c) c->c = CloneChecked(*e.c);
        for (const auto& a : e.args) c->args.push_back(CloneChecked(*a));
        c->locals = e.locals;
        c->castType = e.castType;
        c->type = e.type; c->ref = e.ref; c->index = e.index; c->constValue = e.constValue; c->isPoly = e.isPoly; c->polyBranches = e.polyBranches;
        c->implicitCast = e.implicitCast; c->castFrom = e.castFrom; c->builtin = e.builtin; c->awaitKind = e.awaitKind; c->resumeIndex = e.resumeIndex;
        return c;   // `match` is never present in a default (rejected by IsDefaultConstant)
    }
    static bool IsDefaultConstant(const Expr& e) {
        switch (e.kind) {
            case EK::IntLit: case EK::FloatLit: case EK::BoolLit: case EK::StringLit: return true;
            case EK::Ident: case EK::Member: return e.ref == Ref::EnumValue;
            case EK::Unary: return (e.op == Tok::Minus || e.op == Tok::Plus || e.op == Tok::Bang || e.op == Tok::Tilde) && e.a && IsDefaultConstant(*e.a);
            case EK::Binary: return e.a && e.b && IsDefaultConstant(*e.a) && IsDefaultConstant(*e.b);
            case EK::Ternary: return e.a && e.b && e.c && IsDefaultConstant(*e.a) && IsDefaultConstant(*e.b) && IsDefaultConstant(*e.c);
            case EK::Cast: return e.a && IsDefaultConstant(*e.a);
            case EK::Call:
                if (e.ref != Ref::StructCtor) return false;
                for (const auto& a : e.args) if (!IsDefaultConstant(*a)) return false;
                return true;
            default: return false;
        }
    }

    void CheckParamDefaults() {
        for (FuncSym& fs : out_.funcs) {
            const size_t n = fs.params.size();
            fs.defaults.assign(n, nullptr);
            fs.minArgs = n;
            bool any = false;
            for (const Param* p : fs.defaultSrc) if (p) any = true;
            if (!any) continue;
            size_t firstDefault = n;
            for (size_t i = 0; i < n; ++i) {
                Param* p = fs.defaultSrc[i];
                if (!p) {
                    if (firstDefault < n) {
                        Err(DiagCode::InvalidDeclaration, fs.decl->params[i].loc, "parameter '" + fs.decl->params[i].name + "' needs a default value because the parameter '" + fs.decl->params[firstDefault].name + "' before it has one");
                    }
                    continue;
                }
                if (firstDefault == n) firstDefault = i;
                if (fs.name.rfind("operator", 0) == 0) { Err(DiagCode::InvalidDeclaration, p->loc, "operators cannot have default arguments"); break; }
                if (fs.paramRef[i]) { Err(DiagCode::InvalidDeclaration, p->loc, "a reference parameter cannot have a default value"); continue; }
                ExprP& ex = p->defaultValue;
                cur_ = nullptr; inInit_ = true; scopes_.clear(); allowedAwait_ = nullptr;
                if (ex->kind == EK::InitList) { Err(DiagCode::InvalidDeclaration, ex->loc, "a default value cannot be an initializer list; use a constant expression"); continue; }
                Check(ex);
                if (ex->type == tid::Error || fs.params[i] == tid::Error) { continue; }
                if (!Coerce(ex, fs.params[i])) { continue; }
                if (!IsDefaultConstant(*ex)) {
                    Err(DiagCode::InvalidDeclaration, ex->loc, "a default value must be a constant expression: literals, enum values, struct constructors and operators over those");
                    continue;
                }
                fs.defaults[i] = CloneChecked(*ex);
            }
            inInit_ = false;
            fs.minArgs = firstDefault;   // a default that failed its check stays null: calls that need it return silently (already reported)
        }
    }

    // ===== expressions, statements, effects follow (appended) =====

    // ---- scopes -----------------------------------------------------------------------------------
    void PushScope() { scopes_.emplace_back(); }
    void PopScope() { scopes_.pop_back(); }

    int32_t FindLocal(const std::string& name) const {
        for (size_t i = scopes_.size(); i-- > 0;) {
            auto it = scopes_[i].find(name);
            if (it != scopes_[i].end()) return it->second;
        }
        return -1;
    }

    int32_t DeclareLocal(const std::string& name, TypeId type, bool isConst, const SourceLoc& loc) {
        if (!scopes_.empty() && scopes_.back().count(name)) {
            Err(DiagCode::Redefinition, loc, "'" + name + "' is already declared in this scope");
            return -1;
        }
        LocalSym ls;
        ls.name = name;
        ls.type = type;
        ls.isConst = isConst;
        for (const auto& o : cur_->locals) if (o.name == name) ++ls.shadow;
        cur_->locals.push_back(ls);
        int32_t id = static_cast<int32_t>(cur_->locals.size() - 1);
        scopes_.back()[name] = id;
        return id;
    }

    // ---- effect notes -------------------------------------------------------------------------------
    void NoteGlobal(const GlobalSym& g, bool write, const SourceLoc& loc) {
        if (!cur_) return;
        if (write) cur_->gwrites.insert(static_cast<int32_t>(&g - out_.globals.data()));
        if (g.flags & kGlobalExtern) {
            cur_->usesExtern = true;
            if (!cur_->firstGlobalUse.line) cur_->firstGlobalUse = loc;
            return;
        }
        if (g.flags & kGlobalConst) return;   // immutable: not instance state
        if (write) cur_->writesGlobals = true; else cur_->readsGlobals = true;
        if (!cur_->firstGlobalUse.line) cur_->firstGlobalUse = loc;
    }

    void NoteNative(const NativeFunction& fn, const SourceLoc& loc) {
        if (!cur_) return;
        const NativeInfo& ni = fn.info;
        if (!ni.pure) {
            cur_->callsImpureNative = true;
            if (!cur_->firstImpureCall.line) { cur_->firstImpureCall = loc; cur_->impureWhy = fn.name; }
        }
        if (ni.domain != ThreadDomain::Any) {
            cur_->callsUnsafeNative = true;
            if (!cur_->firstUnsafeCall.line) { cur_->firstUnsafeCall = loc; cur_->unsafeWhy = fn.name; }
        }
        if (!ni.deterministic && !ni.pure) {
            cur_->callsNondetNative = true;
            if (!cur_->firstNondetCall.line) { cur_->firstNondetCall = loc; cur_->nondetWhy = fn.name; }
        }
    }

    // ---- literal handling and conversions -------------------------------------------------------------
    static const char* VariantCtorName(int k) { return k == 0 ? "None" : k == 1 ? "Some" : k == 2 ? "Ok" : k == 3 ? "Error" : k == 5 ? "{...}" : k == 6 ? "null" : "tuple"; }

    ExprP BoolNode(const SourceLoc& loc, bool v) {
        ExprP n = std::make_unique<Expr>();
        n->kind = EK::BoolLit; n->loc = loc; n->bval = v; n->type = tid::Bool;
        return n;
    }

    // An untyped `{...}` list has no type to index, call or convert; it only means something where an array is expected.
    bool RejectUntypedList(const Expr& e, const char* what) {
        if (e.type != tid::VariantLit || !e.isPoly || e.index != 5) return false;
        Err(DiagCode::InvalidDeclaration, e.loc, std::string("an initializer list cannot be ") + what + "; store it in an array variable first");
        return true;
    }

    // An untyped `{...}` list (a poly VariantLit with index 5) against array type `p`: every element must convert to the
    // element type (nested lists recurse through Rank) and a fixed array must have room. `total` sums the element ranks so
    // that overloads such as F(int32[]) and F(double[]) can be told apart.
    bool InitListRank(const Expr& e, TypeId p, int& total) const {
        if (p == tid::Error) return false;
        const TypeKind pk = K(p);
        if (pk != TypeKind::Array && pk != TypeKind::DynArray) return false;
        if (types_.IsMap(p)) return false;
        const TypeDesc& d = types_.Get(p);
        if (pk == TypeKind::Array && e.args.size() > d.count) return false;
        for (const auto& a : e.args) {
            const int r = Rank(*a, d.elem);
            if (r >= kRankNone) return false;
            total += r;
        }
        return true;
    }

    // Gives an untyped `{...}` list the array type it is assigned, passed or returned as. The elements were checked
    // when the list was; here they are converted to the element type (a nested list recursing). Missing trailing
    // elements of a fixed array stay zero, as in a declaration.
    bool ResolveInitList(Expr& e, TypeId target) {
        if (target == tid::Error) return false;
        const TypeKind tk = K(target);
        if ((tk != TypeKind::Array && tk != TypeKind::DynArray) || types_.IsMap(target)) {
            Err(DiagCode::TypeMismatch, e.loc, "an initializer list cannot initialize '" + TN(target) + "'" + (types_.IsMap(target) ? "; add the entries with m[key] = value" : ""));
            return false;
        }
        const TypeDesc& d = types_.Get(target);
        const TypeId elem = d.elem;                       // copied: converting elements may add types
        const uint32_t count = tk == TypeKind::DynArray ? 0xFFFFFFFFu : d.count;
        if (e.args.size() > count) {
            Err(DiagCode::InvalidDeclaration, e.loc, "too many initializers for '" + TN(target) + "' (" + std::to_string(e.args.size()) + " given)");
            return false;
        }
        bool ok = true;
        for (auto& a : e.args) ok = Coerce(a, elem) && ok;
        if (!ok) return false;
        e.type = target;
        e.isPoly = false;
        return true;
    }

    // Does the untyped constructor `e` (None / Some / Ok / Error) have the right shape for variant type `p`?
    bool VariantShapeFits(const Expr& e, TypeId p) const {
        if (e.index == 6) return K(p) == TypeKind::Handle;   // null
        if (e.index == 5) { int r = 0; return InitListRank(e, p, r); }
        if (e.index == 4) {
            auto it = tuples_.find(p);
            if (it == tuples_.end() || it->second.size() != e.args.size()) return false;
            for (size_t i = 0; i < e.args.size(); ++i) if (Rank(*e.args[i], it->second[i]) >= kRankNone) return false;
            return true;
        }
        const VariantInfo* vi = VariantOf(p);
        return vi && ((e.index <= 1) == (vi->kind == 1));
    }

    // Gives an untyped constructor its type: `None` / `Some(x)` become Option<T>, `Ok(x)` / `Error(x)` become Result<T, E>.
    // Rewritten into a struct construction whose unused payload fields are absent (null arguments = zero).
    bool ResolveVariant(Expr& e, TypeId target) {
        const int k = e.index;   // 0 None, 1 Some, 2 Ok, 3 Error, 4 tuple literal, 5 `{...}` initializer list, 6 null
        if (k == 5) return ResolveInitList(e, target);
        if (k == 6) {   // `null`: the empty value of a handle type
            if (K(target) != TypeKind::Handle) {
                Err(DiagCode::TypeMismatch, e.loc, "'null' is the empty value of a handle type and cannot convert to '" + TN(target) + "'");
                return false;
            }
            e.kind = EK::IntLit;
            e.ref = Ref::None;
            e.ival = 0;
            e.constValue = 0;
            e.index = -1;
            e.type = target;
            e.isPoly = false;
            return true;
        }
        if (k == 4) {
            auto it = tuples_.find(target);
            if (it == tuples_.end()) { Err(DiagCode::TypeMismatch, e.loc, "a tuple cannot convert to '" + TN(target) + "'"); return false; }
            if (it->second.size() != e.args.size()) {
                Err(DiagCode::TypeMismatch, e.loc, "a tuple of " + std::to_string(e.args.size()) + " elements cannot convert to '" + TN(target) + "' (" + std::to_string(it->second.size()) + " elements)");
                return false;
            }
            for (size_t i = 0; i < e.args.size(); ++i) if (!Coerce(e.args[i], it->second[i])) return false;
            e.kind = EK::Call;
            e.ref = Ref::StructCtor;
            e.index = static_cast<int32_t>(target);
            e.type = target;
            e.isPoly = false;
            return true;
        }
        const VariantInfo* vi = VariantOf(target);
        if (!vi) {
            Err(DiagCode::TypeMismatch, e.loc, std::string("'") + VariantCtorName(k) + "' builds an " + (k <= 1 ? "Option" : "Result") + ", which cannot convert to '" + TN(target) + "'");
            return false;
        }
        if ((k <= 1) != (vi->kind == 1)) {
            Err(DiagCode::TypeMismatch, e.loc, std::string("'") + VariantCtorName(k) + "' builds an " + (k <= 1 ? "Option" : "Result") + ", but the target type is '" + TN(target) + "'");
            return false;
        }
        std::vector<ExprP> args;
        switch (k) {
            case 0: break;   // zero-initialised: no value
            case 1:
                if (!Coerce(e.args[0], vi->t)) return false;
                args.push_back(BoolNode(e.loc, true));
                args.push_back(std::move(e.args[0]));
                break;
            case 2:
                if (vi->t == tid::Void) {
                    if (!e.args.empty()) { Err(DiagCode::ArgumentCount, e.loc, "'Ok' of '" + TN(target) + "' takes no value; write Ok()"); return false; }
                    args.push_back(BoolNode(e.loc, true));
                } else {
                    if (e.args.size() != 1) { Err(DiagCode::ArgumentCount, e.loc, "'Ok' of '" + TN(target) + "' needs a value of type '" + TN(vi->t) + "'"); return false; }
                    if (!Coerce(e.args[0], vi->t)) return false;
                    args.push_back(BoolNode(e.loc, true));
                    args.push_back(std::move(e.args[0]));
                }
                args.push_back(nullptr);
                break;
            default:
                if (!Coerce(e.args[0], vi->e)) return false;
                args.push_back(BoolNode(e.loc, false));
                if (vi->t != tid::Void) args.push_back(nullptr);
                args.push_back(std::move(e.args[0]));
                break;
        }
        e.kind = EK::Call;
        e.ref = Ref::StructCtor;
        e.index = static_cast<int32_t>(target);
        e.args = std::move(args);
        e.type = target;
        e.isPoly = false;
        return true;
    }

    bool RetypePoly(Expr& e, TypeId target) {
        if (e.type == tid::VariantLit) return ResolveVariant(e, target);
        if (e.type == tid::IntLit) {
            if (types_.IsInteger(target)) {
                if (!Fits(target, e.constValue)) {
                    Err(DiagCode::ConstantOutOfRange, e.loc, "value " + std::to_string(e.constValue) + " does not fit in '" + TN(target) + "'");
                    return false;
                }
            } else if (K(target) == TypeKind::Float) {
                int64_t lim = target == tid::F32 ? (static_cast<int64_t>(1) << 24) : (static_cast<int64_t>(1) << 53);
                if (e.constValue > lim || e.constValue < -lim) {
                    Err(DiagCode::ConstantOutOfRange, e.loc, "integer " + std::to_string(e.constValue) + " cannot be represented exactly as '" + TN(target) + "'");
                    return false;
                }
                e.kind = EK::FloatLit;
                e.fval = static_cast<double>(e.constValue);
                e.f32val = static_cast<float>(e.constValue);
            } else {
                Err(DiagCode::TypeMismatch, e.loc, "cannot convert an integer literal to '" + TN(target) + "'");
                return false;
            }
        } else {
            if (K(target) != TypeKind::Float) {
                Err(DiagCode::TypeMismatch, e.loc, "cannot convert a floating-point literal to '" + TN(target) + "'");
                return false;
            }
            if (target == tid::F32 && std::isinf(e.f32val) && std::isfinite(e.fval)) {
                Err(DiagCode::LiteralOverflow, e.loc, "floating-point literal is out of range for 'float'; use a 'double' (or the 'd' suffix)");
                return false;
            }
        }
        e.type = target;
        e.isPoly = false;
        return true;
    }

    bool IsAutoSyntax(const TypeSyntax& ts) const { return ts.valid && ts.name == "auto" && types_.Find("auto") == tid::Error; }

    // Type of `auto name = init;` after checking the initializer (an error type after a diagnostic).
    TypeId InferAutoLocal(Stmt& s) {
        const TypeSyntax& ts = s.declType;
        if (ts.isRef || ts.isDynArray || !ts.dims.empty() || !ts.args.empty()) {
            Err(DiagCode::InvalidDeclaration, ts.loc, "'auto' cannot be combined with '&', '[]' or type arguments; the type comes from the initializer");
            if (s.expr && s.expr->kind != EK::InitList) { Check(s.expr); }
            return tid::Error;
        }
        if (!s.expr) {
            Err(DiagCode::MissingInitializer, s.loc, "variable '" + s.name + "' is declared 'auto' and needs an initializer to infer its type from");
            return tid::Error;
        }
        if (s.expr->kind == EK::InitList) {
            Err(DiagCode::TypeMismatch, s.expr->loc, "cannot infer the type of 'auto " + s.name + "' from an initializer list; write the array type (e.g. 'int32[] " + s.name + " = {...};')");
            return tid::Error;
        }
        if (!s.exprChecked) {
            allowedAwait_ = AwaitCandidate(s.expr) == s.expr.get() ? s.expr.get() : nullptr;
            Check(s.expr);
            allowedAwait_ = nullptr;
        }
        if (!Finalize(s.expr)) return tid::Error;
        const TypeId t = s.expr->type;
        if (t == tid::Error) return tid::Error;
        if (t == tid::Void) {
            Err(DiagCode::TypeMismatch, s.expr->loc, "cannot infer the type of 'auto " + s.name + "' from a void expression");
            return tid::Error;
        }
        return t;
    }

    bool Finalize(ExprP& e) {
        if (e->type == tid::Error) return false;
        if (!e->isPoly) return true;
        if (e->type == tid::VariantLit && e->index == 4) {   // tuple literal without a target type: element types decide
            std::vector<TypeId> el;
            for (auto& a : e->args) {
                if (!Finalize(a)) return false;
                if (a->type == tid::Void || K(a->type) == TypeKind::Task || K(a->type) == TypeKind::DynArray || types_.IsSpan(a->type)) {
                    Err(DiagCode::InvalidDeclaration, a->loc, "a tuple element cannot be '" + TN(a->type) + "'");
                    return false;
                }
                el.push_back(a->type);
            }
            if (el.size() > 8) { Err(DiagCode::InvalidDeclaration, e->loc, "a tuple can have at most 8 elements; use a struct"); return false; }
            return ResolveVariant(*e, TupleOf(el));
        }
        if (e->type == tid::VariantLit && e->index == 5) {
            Err(DiagCode::TypeMismatch, e->loc, "an initializer list has no type of its own; use it to initialize or assign an array variable, as an array argument, or in 'return'");
            return false;
        }
        if (e->type == tid::VariantLit && e->index == 6) {
            Err(DiagCode::TypeMismatch, e->loc, "cannot infer the type of 'null'; use it where a handle value is expected (an assignment, an argument, a comparison with a handle)");
            return false;
        }
        if (e->type == tid::VariantLit) {
            Err(DiagCode::TypeMismatch, e->loc, std::string("cannot infer the type of '") + VariantCtorName(e->index) + "'; use it where an Option<T> or Result<T, E> is expected");
            return false;
        }
        TypeId t = e->type == tid::IntLit ? (Fits(tid::I32, e->constValue) ? tid::I32 : tid::I64) : tid::F32;
        return RetypePoly(*e, t);
    }

    void Wrap(ExprP& e, TypeId to) {
        ExprP c = std::make_unique<Expr>();
        c->kind = EK::Cast;
        c->loc = e->loc;
        c->implicitCast = true;
        c->castFrom = e->type;
        c->type = to;
        c->a = std::move(e);
        e = std::move(c);
    }

    // `c ? 0.1 : 0.2` assigned to a double must hold the exact double literals, and `uint8 u = c ? 200 : 1` must range-check the literals
    // rather than their provisional int32 type. A ternary whose branches are untyped numeric literals (or, recursively, such ternaries)
    // is therefore given a provisional common type and flagged `polyBranches`; Coerce re-targets the literals to the real destination.
    static bool LiteralLike(const Expr& x) {
        if (x.kind == EK::Ternary) return x.polyBranches;
        return x.isPoly && (x.type == tid::IntLit || x.type == tid::FloatLit);
    }
    // untyped literal leaf that has already been given its provisional type, or a flagged ternary of such
    static bool LiteralShapeOk(const Expr& x) {
        if (x.kind == EK::Ternary) return x.polyBranches && x.b && x.c && LiteralShapeOk(*x.b) && LiteralShapeOk(*x.c);
        return !x.isPoly && (x.kind == EK::IntLit || x.kind == EK::FloatLit);
    }
    bool ApplyLiteralTarget(Expr& x, TypeId target) {
        if (x.kind == EK::Ternary) {
            if (!ApplyLiteralTarget(*x.b, target) || !ApplyLiteralTarget(*x.c, target)) return false;
            x.type = target;   // the flag stays: an enclosing ternary may still re-target this one
            return true;
        }
        x.type = x.kind == EK::IntLit ? tid::IntLit : tid::FloatLit;
        x.isPoly = true;
        return RetypePoly(x, target);
    }
    // Returns 0 when the rule does not apply (the ordinary conversion rules decide), 1 on success, 2 after a diagnostic.
    int RetargetLiteralTernary(Expr& t, TypeId target) {
        const bool intTarget = types_.IsInteger(target) && types_.IsInteger(t.type);
        if (!intTarget && K(target) != TypeKind::Float) return 0;
        if (!LiteralShapeOk(t)) return 0;
        if (!ApplyLiteralTarget(t, target)) return 2;
        t.polyBranches = false;
        return 1;
    }

    bool Coerce(ExprP& e, TypeId target) {
        TypeId from = e->type;
        if (from == tid::Error || target == tid::Error) return false;
        if (e->isPoly) return RetypePoly(*e, target);
        if (from == target) return true;
        if (e->kind == EK::Ternary && e->polyBranches) {
            const int r = RetargetLiteralTernary(*e, target);
            if (r != 0) return r == 1;
        }
        if (ImplicitConvertible(from, target)) { Wrap(e, target); return true; }
        if (SpanConv(*e, target)) { Wrap(e, target); return true; }
        if (auto tp = spans_.find(target); tp != spans_.end() && K(from) == TypeKind::DynArray && types_.Get(from).elem == tp->second.elem) {
            if (e->kind != EK::Ident) Err(DiagCode::TypeMismatch, e->loc, "a temporary array cannot be viewed as a span; store it in a variable first");
            else Err(DiagCode::AssignToConst, e->loc, "array '" + e->name + "' is read-only here; take a ReadOnlySpan<" + TN(tp->second.elem) + "> or copy it with Clone()");
            return false;
        }
        if (spans_.count(target) && spans_.count(from) && types_.Get(from).name.compare(0, 4, "Read") == 0) {
            Err(DiagCode::AssignToConst, e->loc, "a ReadOnlySpan cannot be converted to a writable '" + TN(target) + "'");
            return false;
        }
        std::vector<std::string> notes;
        if (types_.IsNumeric(from) && types_.IsNumeric(target))
            notes.push_back("use an explicit conversion: " + TN(target) + "(expression)");
        Err(DiagCode::TypeMismatch, e->loc, "cannot implicitly convert '" + TN(from) + "' to '" + TN(target) + "'", notes);
        return false;
    }

    // double -> float with overflow made explicit (an out-of-range static_cast is undefined behaviour): +-infinity marks "does not fit".
    static float ToF32Saturating(double v) {
        if (std::isnan(v)) return static_cast<float>(v);
        const double overflowAt = std::ldexp(1.0, 128) - std::ldexp(1.0, 103);   // round-to-nearest-even overflows from here on
        if (v >= overflowAt) return std::numeric_limits<float>::infinity();
        if (v <= -overflowAt) return -std::numeric_limits<float>::infinity();
        return static_cast<float>(v);
    }

    void MakePolyFloat(Expr& e) {
        e.kind = EK::FloatLit;
        e.fval = static_cast<double>(e.constValue);
        e.f32val = static_cast<float>(e.constValue);
        e.type = tid::FloatLit;
    }

    TypeId Unify(ExprP& a, ExprP& b, const SourceLoc& loc) {
        TypeId ta = a->type, tb = b->type;
        if (ta == tid::Error || tb == tid::Error) return tid::Error;
        if (a->isPoly && b->isPoly && (ta == tid::VariantLit || tb == tid::VariantLit)) {
            Err(DiagCode::TypeMismatch, loc, (a->index == 5 || b->index == 5) ? "cannot infer the type of an initializer list here; give the value a type first" : (a->index == 6 && b->index == 6) ? "cannot compare 'null' with 'null'; one side needs a handle type" : "cannot infer the type of an Option/Result constructor here; give the value a type first");
            return tid::Error;
        }
        if (a->isPoly && b->isPoly) {
            if (ta == tb) return ta;
            MakePolyFloat(ta == tid::IntLit ? *a : *b);
            return tid::FloatLit;
        }
        if (a->isPoly) return RetypePoly(*a, tb) ? tb : tid::Error;
        if (b->isPoly) return RetypePoly(*b, ta) ? ta : tid::Error;
        if (ta == tb) return ta;
        if (ImplicitConvertible(ta, tb)) { Wrap(a, tb); return tb; }
        if (ImplicitConvertible(tb, ta)) { Wrap(b, ta); return ta; }
        Err(DiagCode::InvalidOperands, loc, "operands have types '" + TN(ta) + "' and '" + TN(tb) + "'; insert an explicit conversion");
        return tid::Error;
    }

    ExprP PolyLeaf(const SourceLoc& loc, bool isFloat, int64_t iv, double dv) {
        ExprP n = std::make_unique<Expr>();
        n->loc = loc;
        n->isPoly = true;
        if (isFloat) {
            n->kind = EK::FloatLit; n->fval = dv; n->f32val = ToF32Saturating(dv); n->type = tid::FloatLit;
        } else {
            n->kind = EK::IntLit; n->constValue = iv; n->ival = static_cast<uint64_t>(iv); n->type = tid::IntLit;
        }
        return n;
    }

    // Both operands are poly literals of the same kind: evaluate at compile time.
    bool FoldBinary(ExprP& e) {
        Tok op = e->op;
        const SourceLoc loc = e->loc;
        if (e->a->type == tid::IntLit) {
            int64_t x = e->a->constValue, y = e->b->constValue, r = 0;
            bool ov = false;
            switch (op) {
                case Tok::Plus: ov = AddOv64(x, y, r); break;
                case Tok::Minus: ov = SubOv64(x, y, r); break;
                case Tok::Star: ov = MulOv64(x, y, r); break;
                case Tok::Slash:
                case Tok::Percent:
                    if (y == 0) { Err(DiagCode::ConstantOutOfRange, loc, "division by zero in constant expression"); return false; }
                    r = op == Tok::Slash ? x / y : x % y;
                    break;
                case Tok::Amp: r = x & y; break;
                case Tok::Pipe: r = x | y; break;
                case Tok::Caret: r = x ^ y; break;
                case Tok::Shl:
                    if (y < 0 || y > 62 || x < 0 || x > (std::numeric_limits<int64_t>::max() >> y)) ov = true;
                    else r = x << y;
                    break;
                case Tok::Shr:
                    if (y < 0 || y > 63) ov = true; else r = x >> y;
                    break;
                default: return false;
            }
            if (ov) { Err(DiagCode::ConstantOutOfRange, loc, "constant expression overflows 64 bits"); return false; }
            e = PolyLeaf(loc, false, r, 0);
            return true;
        }
        double x = e->a->fval, y = e->b->fval, r = 0;
        switch (op) {
            case Tok::Plus: r = x + y; break;
            case Tok::Minus: r = x - y; break;
            case Tok::Star: r = x * y; break;
            case Tok::Slash:
                if (y == 0) { Err(DiagCode::ConstantOutOfRange, loc, "division by zero in constant expression"); return false; }
                r = x / y;
                break;
            case Tok::Percent:   // DesignAdditions AQ: C fmod (exact in double; the sign follows the left operand)
                if (y == 0) { Err(DiagCode::ConstantOutOfRange, loc, "division by zero in constant expression"); return false; }
                r = std::fmod(x, y);
                break;
            default: return false;
        }
        e = PolyLeaf(loc, true, 0, r);
        return true;
    }

    static Tok BaseOp(Tok assignOp) {
        switch (assignOp) {
            case Tok::PlusAssign: return Tok::Plus;
            case Tok::MinusAssign: return Tok::Minus;
            case Tok::StarAssign: return Tok::Star;
            case Tok::SlashAssign: return Tok::Slash;
            case Tok::PercentAssign: return Tok::Percent;
            case Tok::AmpAssign: return Tok::Amp;
            case Tok::PipeAssign: return Tok::Pipe;
            case Tok::CaretAssign: return Tok::Caret;
            case Tok::ShlAssign: return Tok::Shl;
            case Tok::ShrAssign: return Tok::Shr;
            default: return Tok::Assign;
        }
    }

    bool IsFlagsEnum(TypeId t) const { return K(t) == TypeKind::Enum && types_.Get(t).flags; }

    // ---- expression dispatch ------------------------------------------------------------------------------
    TypeId Check(ExprP& e) {
        TypeId t = CheckInner(e);
        e->type = t;
        return t;
    }

    TypeId RequireBool(ExprP& e, const char* what) {
        TypeId t = Check(e);
        if (t == tid::Error) return t;
        if (t != tid::Bool) {
            Err(DiagCode::TypeMismatch, e->loc, std::string(what) + " must be of type 'bool' but is '" + TN(t) + "'");
            return tid::Error;
        }
        return t;
    }

    TypeId CheckInner(ExprP& e) {
        switch (e->kind) {
            case EK::IntLit: {
                e->constValue = static_cast<int64_t>(e->ival);
                if (e->litFlags & kLitUnsigned) return ((e->litFlags & kLitLong) || e->ival > 0xFFFFFFFFull) ? tid::U64 : tid::U32;
                if (e->litFlags & kLitLong) {
                    if (e->ival > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
                        Err(DiagCode::LiteralOverflow, e->loc, "literal does not fit in int64; add 'u' for unsigned");
                        return tid::Error;
                    }
                    return tid::I64;
                }
                if (e->ival <= static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) { e->isPoly = true; return tid::IntLit; }
                if (e->litFlags & kLitNonDecimal) return tid::U64;
                Err(DiagCode::LiteralOverflow, e->loc, "decimal literal does not fit in int64; add the 'u' suffix for an unsigned 64-bit value");
                return tid::Error;
            }
            case EK::FloatLit:
                if ((e->litFlags & kLitF32) && std::isinf(e->f32val) && std::isfinite(e->fval)) {
                    Err(DiagCode::LiteralOverflow, e->loc, "floating-point literal is out of range for 'float'");
                    return tid::Error;
                }
                if (e->litFlags & kLitF32) return tid::F32;
                if (e->litFlags & kLitF64) return tid::F64;
                e->isPoly = true;
                return tid::FloatLit;
            case EK::BoolLit: return tid::Bool;
            case EK::StringLit: return tid::String;
            case EK::Ident: return CheckIdent(e);
            case EK::Member: return CheckMember(e);
            case EK::Index: return CheckIndex(e);
            case EK::InitList: {   // untyped until it meets a target (assignment, argument, return): see ResolveInitList
                bool listOk = true;
                for (auto& a : e->args) { Check(a); if (a->type == tid::Error) listOk = false; }
                if (!listOk) return tid::Error;
                e->isPoly = true;
                e->index = 5;
                return tid::VariantLit;
            }
            case EK::Unary: return CheckUnary(e);
            case EK::Binary: return CheckBinary(e);
            case EK::Assign: return CheckAssign(e);
            case EK::Ternary: return CheckTernary(e);
            case EK::Call: return CheckCall(e, CallCtx::Plain);
            case EK::Cast: {
                TypeId to = ResolveType(e->castType, false);
                if (to == tid::Error) return tid::Error;
                return CheckCast(e, to);
            }
            case EK::Spawn: return CheckSpawn(e);
            case EK::Await: return CheckAwait(e);
            case EK::Group: return CheckGroup(e);
            case EK::Try: return CheckTry(e);
            case EK::MatchExpr: return CheckMatchExpr(e);
            case EK::Tuple: {
                for (auto& a : e->args) Check(a);
                for (auto& a : e->args) if (a->type == tid::Error) return tid::Error;
                e->ref = Ref::Variant;
                e->index = 4;
                e->isPoly = true;
                return tid::VariantLit;
            }
        }
        return tid::Error;
    }

    TypeId CheckIdent(ExprP& e) {
        if (curEnumValues_) {
            for (const auto& v : *curEnumValues_) {
                if (v.name == e->name) {
                    SourceLoc l = e->loc;
                    e = PolyLeaf(l, false, v.value, 0);
                    return tid::IntLit;
                }
            }
        }
        int32_t li = FindLocal(e->name);
        if (li >= 0) {
            e->ref = Ref::Local;
            e->index = li;
            return cur_->locals[static_cast<size_t>(li)].type;
        }
        auto git = globalByName_.find(e->name);
        if (git != globalByName_.end()) {
            const GlobalSym& g = out_.globals[static_cast<size_t>(git->second)];
            e->ref = (g.flags & kGlobalExtern) ? Ref::Extern : Ref::Global;
            e->index = git->second;
            NoteGlobal(g, false, e->loc);
            return g.type;
        }
        if (funcsByName_.count(e->name) || nativesByName_.count(e->name)) {
            Err(DiagCode::TypeMismatch, e->loc, "function '" + e->name + "' cannot be used as a value; call it with ()");
            return tid::Error;
        }
        TypeId et = types_.Find(e->name);
        if (et != tid::Error) {
            Err(DiagCode::TypeMismatch, e->loc, "type '" + e->name + "' cannot be used as a value");
            return tid::Error;
        }
        if (e->name == "None") {
            e->ref = Ref::Variant;
            e->index = 0;
            e->isPoly = true;
            return tid::VariantLit;
        }
        if (e->name == "null") {   // the empty handle; takes its handle type from the context
            e->ref = Ref::Variant;
            e->index = 6;
            e->isPoly = true;
            return tid::VariantLit;
        }
        Err(DiagCode::UnknownSymbol, e->loc, "unknown identifier '" + e->name + "'");
        return tid::Error;
    }

    // True when evaluating `x` for `x.Length` of a fixed array can have no effect and no fault: names, field selections and
    // literal indices (a literal index was already range-checked by CheckIndex).
    static bool IsLengthBaseSimple(const Expr& x) {
        switch (x.kind) {
            case EK::Ident: return true;
            case EK::Member: return x.a && IsLengthBaseSimple(*x.a);
            case EK::Index: return x.a && x.b && x.b->kind == EK::IntLit && IsLengthBaseSimple(*x.a);
            default: return false;
        }
    }

    TypeId CheckMember(ExprP& e) {
        if (e->a->kind == EK::Ident && FindLocal(e->a->name) < 0 && !globalByName_.count(e->a->name)) {
            TypeId et = types_.Find(e->a->name);
            if (et != tid::Error && K(et) == TypeKind::Enum) {
                const TypeDesc& d = types_.Get(et);
                for (size_t i = 0; i < d.enumerators.size(); ++i) {
                    if (d.enumerators[i].name == e->name) {
                        e->ref = Ref::EnumValue;
                        e->index = static_cast<int32_t>(i);
                        e->constValue = d.enumerators[i].value;
                        return et;
                    }
                }
                Err(DiagCode::UnknownSymbol, e->loc, "enum '" + d.name + "' has no enumerator '" + e->name + "'");
                return tid::Error;
            }
        }
        const bool groupOk = groupOk_;
        groupOk_ = e->a->kind == EK::Member;
        TypeId t = Check(e->a);
        groupOk_ = false;
        if (t == tid::Error) return tid::Error;
        if (RejectUntypedList(*e->a, "used with '.'")) return tid::Error;
        if (t == tid::VariantLit && e->a->isPoly && e->a->index == 4) {
            if (!Finalize(e->a)) return tid::Error;
            t = e->a->type;
        }
        if (auto rc = races_.find(t); rc != races_.end()) {
            const std::string n = e->name;
            if (n == "Winner") e->name = "$winner";
            else if (n.size() > 4 && n.compare(0, 4, "Item") == 0 && n.find_first_not_of("0123456789", 4) == std::string::npos) {
                const size_t k = static_cast<size_t>(std::atoi(n.c_str() + 4));
                if (k >= rc->second.size()) { Err(DiagCode::UnknownSymbol, e->loc, "'" + TN(t) + "' has branches Item0 .. Item" + std::to_string(rc->second.size() - 1)); return tid::Error; }
                if (rc->second[k] == tid::Void) { Err(DiagCode::UnknownSymbol, e->loc, "branch " + std::to_string(k) + " of '" + TN(t) + "' has no value"); return tid::Error; }
                const TypeDesc& d = types_.Get(t);
                for (const auto& f : d.fields) if (f.name == "$v" + std::to_string(k)) e->index = static_cast<int32_t>(f.slot);
                e->ref = Ref::VariantGet;
                e->builtin = 3;
                e->constValue = static_cast<int64_t>(k);
                return rc->second[k];
            } else {
                Err(DiagCode::UnknownSymbol, e->loc, "'" + TN(t) + "' has no member '" + n + "'; use Winner (the index of the winning branch) or Item0 .. Item" + std::to_string(rc->second.size() - 1));
                return tid::Error;
            }
        }
        if (auto tup = tuples_.find(t); tup != tuples_.end()) {
            const std::string n = e->name;
            size_t k = tup->second.size();
            if (n.size() > 4 && n.compare(0, 4, "Item") == 0 && n.find_first_not_of("0123456789", 4) == std::string::npos) k = static_cast<size_t>(std::atoi(n.c_str() + 4));
            if (k >= tup->second.size()) {
                Err(DiagCode::UnknownSymbol, e->loc, "tuple '" + TN(t) + "' has no member '" + n + "'; its elements are Item0 .. Item" + std::to_string(tup->second.size() - 1));
                return tid::Error;
            }
            e->name = "$" + std::to_string(k);
        }
        if (auto sp = spans_.find(t); sp != spans_.end()) {
            if (e->name != "Length") {
                Err(DiagCode::UnknownSymbol, e->loc, "'" + TN(t) + "' has no member '" + e->name + "'; use Length, Slice(start, length) or an index");
                return tid::Error;
            }
            e->name = "$len";
            e->ref = Ref::Field;
            e->index = 2;
            e->constValue = 2;
            return tid::U32;
        }
        if (K(t) == TypeKind::Array && e->name == "Length") {   // fixed array: a uint32 constant (DesignAdditions AI)
            const uint32_t n = types_.Get(t).count;
            if (IsLengthBaseSimple(*e->a)) {
                // Nothing to evaluate: become the constant itself, so that `a[a.Length]` is still caught at compile time.
                ExprP lit = std::make_unique<Expr>();
                lit->kind = EK::IntLit;
                lit->loc = e->loc;
                lit->ival = n;
                lit->litFlags = kLitUnsigned;
                lit->constValue = static_cast<int64_t>(n);
                e = std::move(lit);
                return tid::U32;
            }
            e->ref = Ref::ArrayLength;   // the operand has effects or can fault: codegen evaluates it, then loads the constant
            e->builtin = 1;
            e->constValue = static_cast<int64_t>(n);
            return tid::U32;
        }
        if (K(t) == TypeKind::DynArray && (e->name == "Length" || (e->name == "Count" && types_.IsMap(t)))) {
            e->ref = Ref::ArrayLength;
            return tid::U32;
        }
        if (const VariantInfo* vi = VariantOf(t)) {
            const std::string n = e->name;
            if (vi->kind == 1 && n == "HasValue") e->name = "$has";
            else if (vi->kind == 2 && (n == "IsOk" || n == "IsError")) e->name = "$ok";
            else if (n == "Value" || (vi->kind == 2 && n == "Error")) {
                const bool wantError = n == "Error";
                if (!wantError && vi->t == tid::Void) { Err(DiagCode::UnknownSymbol, e->loc, "'" + TN(t) + "' has no value; it only reports success or an error"); return tid::Error; }
                e->ref = Ref::VariantGet;
                e->builtin = wantError ? 2 : 1;
                e->index = static_cast<int32_t>(wantError ? vi->errorSlot : vi->valueSlot);
                return wantError ? vi->e : vi->t;
            } else {
                Err(DiagCode::UnknownSymbol, e->loc, "'" + TN(t) + "' has no member '" + n + "'; available: " +
                    (vi->kind == 1 ? "HasValue, Value, ValueOr(default)" : "IsOk, IsError, Value, Error, ValueOr(default)"));
                return tid::Error;
            }
            if (n == "IsError") {   // !result.$ok
                ExprP inner = std::make_unique<Expr>();
                inner->kind = EK::Member; inner->loc = e->loc; inner->name = "$ok";
                inner->a = std::move(e->a);
                inner->ref = Ref::Field; inner->index = 0; inner->constValue = 0; inner->type = tid::Bool;
                e->kind = EK::Unary; e->op = Tok::Bang; e->a = std::move(inner); e->name.clear();
                return tid::Bool;
            }
        }
        if (K(t) == TypeKind::Struct) {
            const TypeDesc& d = types_.Get(t);
            for (size_t i = 0; i < d.fields.size(); ++i) {
                if (d.fields[i].name == e->name) {
                    e->ref = Ref::Field;
                    e->index = static_cast<int32_t>(i);
                    e->constValue = d.fields[i].slot;
                    return d.fields[i].type;
                }
            }
            Err(DiagCode::UnknownSymbol, e->loc, "struct '" + d.name + "' has no field '" + e->name + "'");
            return tid::Error;
        }
        if (t == tid::String) {   // `s.Length` is the byte length, through the native "string.Length" (see rscript_stdlib_string.cpp)
            if (e->name != "Length") {
                Err(DiagCode::UnknownSymbol, e->loc, "'string' has no member '" + e->name + "'; use Length, an index s[i], or a member function such as Contains(x), IndexOf(x), Substring(start, length)");
                return tid::Error;
            }
            e->kind = EK::Call;
            e->name = "string.Length";
            e->isMethod = false;
            e->args.clear();
            e->args.push_back(std::move(e->a));
            return CheckCall(e, CallCtx::Plain, true);
        }
        if (K(t) == TypeKind::Handle) return CheckHandleGroup(e, t, groupOk);
        Err(DiagCode::UnknownSymbol, e->loc, "type '" + TN(t) + "' has no member '" + e->name + "'");
        return tid::Error;
    }

    // Checks an initializer for a variable of type `t`; `{...}` lists initialise arrays element by element
    // (missing trailing elements stay zero).
    bool CheckInit(ExprP& e, TypeId t) {
        if (e->kind == EK::InitList) {
            if (t == tid::Error) return false;
            if ((K(t) != TypeKind::Array && K(t) != TypeKind::DynArray) || types_.IsMap(t)) {
                Err(DiagCode::TypeMismatch, e->loc, "an initializer list cannot initialize '" + TN(t) + "'" + (types_.IsMap(t) ? "; add the entries with m[key] = value" : ""));
                return false;
            }
            const TypeDesc& d = types_.Get(t);
            TypeId elem = d.elem;
            uint32_t count = d.kind == TypeKind::DynArray ? 0xFFFFFFFFu : d.count;
            bool ok = true;
            if (e->args.size() > count) {
                Err(DiagCode::InvalidDeclaration, e->loc, "too many initializers for '" + TN(t) + "' (" + std::to_string(e->args.size()) + " given)");
                ok = false;
            }
            for (auto& a : e->args) ok = CheckInit(a, elem) && ok;
            e->type = ok ? t : tid::Error;
            return ok;
        }
        Check(e);
        return e->type != tid::Error && t != tid::Error && Coerce(e, t);
    }

    TypeId CheckIndex(ExprP& e) {
        TypeId at = Check(e->a);
        TypeId it = Check(e->b);
        if (at == tid::Error || it == tid::Error) return tid::Error;
        if (RejectUntypedList(*e->a, "indexed") || RejectUntypedList(*e->b, "used as an index")) return tid::Error;
        if (at == tid::String) {   // s[i]: the byte at i (read-only), through the native "string.At"; bounds-checked
            e->kind = EK::Call;
            e->name = "string.At";
            e->isMethod = false;
            e->args.clear();
            e->args.push_back(std::move(e->a));
            e->args.push_back(std::move(e->b));
            return CheckCall(e, CallCtx::Plain, true);
        }
        if (types_.IsMap(at) && e->builtin != 50) return CheckMapIndex(e, at);   // builtin 50: the raw entry access of a map loop
        if (K(at) != TypeKind::Array && K(at) != TypeKind::DynArray && !spans_.count(at)) {
            Err(DiagCode::InvalidOperands, e->loc, "type '" + TN(at) + "' cannot be indexed");
            return tid::Error;
        }
        if (e->b->isPoly && it == tid::IntLit) { if (!Finalize(e->b)) return tid::Error; it = e->b->type; }
        if (!types_.IsInteger(it)) {
            Err(DiagCode::TypeMismatch, e->b->loc, "array index must be an integer but is '" + TN(it) + "'");
            return tid::Error;
        }
        if (auto sp = spans_.find(at); sp != spans_.end()) return sp->second.elem;
        const TypeDesc& d = types_.Get(at);
        if (d.kind == TypeKind::DynArray) return d.elem;
        if (e->b->kind == EK::IntLit) {
            int64_t v = e->b->constValue;
            if (v < 0 || static_cast<uint64_t>(v) >= d.count) {
                Err(DiagCode::IndexOutOfRange, e->b->loc, "index " + std::to_string(v) + " is out of range for '" + d.name + "'");
                return tid::Error;
            }
        }
        return d.elem;
    }

    // ---- Map<K, V> (DesignAdditions AR) ------------------------------------------------------------------------------------
    // A map is a dynamic array of entries {key, value} kept sorted by key. Operations are built from checked array nodes:
    //   m[k]            ->  Member(Index(m, MapIdx(m, k)), value)     (builtin 41 marks the Member; MapIdx faults KeyNotFound)
    //   m[k] = v        ->  MapSet(m, k, v)                           (CheckAssign; inserts or replaces)
    // MapIdx / Contains / Remove / MapSet are ArrayMethod calls with builtin 30 / 31 / 32 / 33.
    ExprP MakeMapCall(ExprP recv, int builtin, const char* name, std::vector<ExprP> args, TypeId type, const SourceLoc& loc) {
        ExprP c = std::make_unique<Expr>();
        c->kind = EK::Call;
        c->loc = loc;
        c->name = name;
        c->isMethod = true;
        c->a = std::move(recv);
        c->args = std::move(args);
        c->ref = Ref::ArrayMethod;
        c->builtin = builtin;
        c->type = type;
        return c;
    }

    TypeId CheckMapIndex(ExprP& e, TypeId at) {
        if (e->a->kind != EK::Ident) {
            Err(DiagCode::TypeMismatch, e->loc, "a map must be a variable to be indexed; store the temporary map in a variable first");
            return tid::Error;
        }
        const TypeId keyT = types_.MapKey(at), valT = types_.MapValue(at), entry = types_.Get(at).elem;
        if (!Coerce(e->b, keyT)) return tid::Error;
        ExprP recv = NewIdent(e->a->name, e->loc);
        if (Check(recv) == tid::Error) return tid::Error;
        std::vector<ExprP> margs;
        margs.push_back(std::move(e->b));
        ExprP idx = MakeMapCall(std::move(recv), 30, "$mapindex", std::move(margs), tid::U32, e->loc);
        ExprP ix = std::make_unique<Expr>();
        ix->kind = EK::Index;
        ix->loc = e->loc;
        ix->a = std::move(e->a);
        ix->b = std::move(idx);
        ix->builtin = 50;
        ix->type = entry;
        e->kind = EK::Member;
        e->name = "value";
        e->a = std::move(ix);
        e->b.reset();
        e->ref = Ref::Field;
        e->index = 1;
        e->constValue = types_.Get(entry).fields[1].slot;
        e->builtin = 41;
        return valT;
    }

    // Contains / ContainsKey / Remove / Clear / Clone of a map. e->builtin: 31 Contains, 32 Remove, 5 Clear, 6 Clone.
    TypeId CheckMapMethod(ExprP& e, CallCtx ctx, TypeId rt) {
        for (auto& a : e->args) Check(a);
        if (ctx != CallCtx::Plain) {
            Err(DiagCode::SpawnTarget, e->loc, "a map member function cannot be spawned or awaited");
            return tid::Error;
        }
        for (auto& a : e->args) if (a->type == tid::Error) return tid::Error;
        const std::string& n = e->name;
        size_t want = 1;
        if (n == "Contains" || n == "ContainsKey") e->builtin = 31;
        else if (n == "Remove") e->builtin = 32;
        else if (n == "TryGet") e->builtin = 34;
        else if (n == "GetOrDefault") { e->builtin = 34; want = 2; }
        else if (n == "Clear") { e->builtin = 5; want = 0; }
        else if (n == "Clone") { e->builtin = 6; want = 0; }
        else {
            Err(DiagCode::UnknownSymbol, e->loc, "map '" + TN(rt) + "' has no member function '" + n + "'; available: Contains(key), Remove(key), TryGet(key), GetOrDefault(key, fallback), Clear(), Clone() and the members Count / Length");
            return tid::Error;
        }
        if (e->args.size() != want) {
            Err(DiagCode::ArgumentCount, e->loc, "'" + n + "' takes " + std::to_string(want) + " argument(s) but " + std::to_string(e->args.size()) + " were given");
            return tid::Error;
        }
        e->ref = Ref::ArrayMethod;
        if (e->builtin == 6) return rt;
        if (e->a->kind != EK::Ident) {
            Err(DiagCode::TypeMismatch, e->loc, "'" + n + "' needs a map variable");
            return tid::Error;
        }
        if (e->builtin != 31 && e->builtin != 34 && !CheckAssignable(e->a, true)) return tid::Error;
        if (want >= 1 && !Coerce(e->args[0], types_.MapKey(rt))) return tid::Error;
        if (e->builtin == 34) {
            const TypeId valT = types_.MapValue(rt);
            const TypeId opt = MakeVariant(true, valT, tid::Void);
            if (want == 2) {
                // GetOrDefault(k, d) is TryGet(k).ValueOr(d)
                if (!Coerce(e->args[1], valT)) return tid::Error;
                ExprP fallback = std::move(e->args[1]);
                e->args.pop_back();
                e->type = opt;
                ExprP self = std::move(e);
                ExprP get = std::make_unique<Expr>();
                get->kind = EK::Call;
                get->loc = self->loc;
                get->name = "ValueOr";
                get->isMethod = true;
                get->a = std::move(self);
                get->args.push_back(std::move(fallback));
                get->ref = Ref::VariantGet;
                get->builtin = 1;
                get->index = static_cast<int32_t>(VariantOf(opt)->valueSlot);
                e = std::move(get);
                return valT;
            }
            return opt;
        }
        return e->builtin == 5 ? tid::Void : tid::Bool;
    }

    bool IsLvalue(const Expr& e) const {
        if (e.kind == EK::Index) return e.a && (spans_.count(e.a->type) != 0 || IsLvalue(*e.a));   // a span element lives in the array
        if (e.kind == EK::Member && e.ref == Ref::Field) return e.a && IsLvalue(*e.a);
        return e.kind == EK::Ident && (e.ref == Ref::Local || e.ref == Ref::Global || e.ref == Ref::Extern);
    }

    bool CheckAssignable(ExprP& lhs, bool noteWrite) {
        if (lhs->type == tid::Error) return false;
        if (!IsLvalue(*lhs)) { Err(DiagCode::NotAssignable, lhs->loc, "expression is not assignable"); return false; }
        for (const Expr* c = lhs.get(); c && (c->kind == EK::Member || c->kind == EK::Index); c = c->a.get()) {
            if (c->kind == EK::Index && c->a) {
                auto sp = spans_.find(c->a->type);
                if (sp != spans_.end()) {
                    if (sp->second.ro) { Err(DiagCode::AssignToConst, lhs->loc, "elements of a ReadOnlySpan cannot be modified"); return false; }
                    return true;   // the write goes to the viewed array, whatever the span variable is
                }
            }
            if (c->kind == EK::Member && c->a && spans_.count(c->a->type)) {
                Err(DiagCode::AssignToConst, lhs->loc, "the length of a span is read-only");
                return false;
            }
            if (c->kind == EK::Member && c->a && (tuples_.count(c->a->type) || races_.count(c->a->type))) {
                Err(DiagCode::AssignToConst, lhs->loc, "tuple elements are read-only; unpack the tuple into variables or build a new tuple");
                return false;
            }
        }
        const Expr* root = lhs.get();
        while (root->kind == EK::Member || root->kind == EK::Index) root = root->a.get();
        if (root->ref == Ref::Local) {
            const LocalSym& rl = cur_->locals[static_cast<size_t>(root->index)];
            if (rl.isParam && K(rl.type) == TypeKind::DynArray && rl.refKind != 2) {
                // Array arguments are passed by reference (no copy) for speed, so the callee may not modify them.
                Err(DiagCode::AssignToConst, lhs->loc, "array parameter '" + root->name + "' is read-only; copy it with Clone() to modify it");
                return false;
            }
            if (cur_->locals[static_cast<size_t>(root->index)].isConst) {
                if (rl.rangeVar)
                    Err(DiagCode::AssignToConst, lhs->loc, "'" + root->name + "' is a read-only loop variable of an integer range",
                        {"copy it into a local to change it: int32 j = " + root->name + ";"});
                else if (rl.loopVar)
                    Err(DiagCode::AssignToConst, lhs->loc, "'" + root->name + "' is a read-only loop variable (a copy of the element)",
                        {"to modify the elements, loop over the indices: for (uint32 i = 0; i < a.Length; ++i) a[i] ..."});
                else Err(DiagCode::AssignToConst, lhs->loc, "cannot assign to const '" + root->name + "'");
                return false;
            }
        } else {
            const GlobalSym& g = out_.globals[static_cast<size_t>(root->index)];
            if (g.flags & kGlobalConst) { Err(DiagCode::AssignToConst, lhs->loc, "cannot assign to const global '" + g.name + "'"); return false; }
            if (g.flags & kGlobalExtern) {
                if (g.flags & kGlobalReadOnly) { Err(DiagCode::NotAssignable, lhs->loc, "extern global '" + g.name + "' is read-only"); return false; }
            }
            if (noteWrite) NoteGlobal(g, true, lhs->loc);
        }
        return true;
    }

    TypeId CheckUnary(ExprP& e) {
        Tok op = e->op;
        Check(e->a);
        if (e->a->type == tid::VariantLit) { Err(DiagCode::InvalidOperands, e->loc, e->a->index == 5 ? "operator is not defined for an initializer list" : "operator is not defined for an untyped Option/Result constructor"); return tid::Error; }
        TypeId t = e->a->type;
        if (t == tid::Error) return tid::Error;
        if (K(t) == TypeKind::Struct) {
            if (op == Tok::PlusPlus || op == Tok::MinusMinus) { Err(DiagCode::InvalidOperands, e->loc, "'++'/'--' cannot be applied to a struct"); return tid::Error; }
            return SyntheticCall(e, std::string("operator") + TokName(op));
        }
        if (op == Tok::PlusPlus || op == Tok::MinusMinus) {
            if (!CheckAssignable(e->a, true)) return tid::Error;
            if (!types_.IsNumeric(t)) {
                Err(DiagCode::InvalidOperands, e->loc, "'++'/'--' require a numeric variable but operand is '" + TN(t) + "'");
                return tid::Error;
            }
            return t;
        }
        if (op == Tok::Bang) {
            if (t != tid::Bool) { Err(DiagCode::InvalidOperands, e->loc, "'!' requires 'bool' but operand is '" + TN(t) + "'"); return tid::Error; }
            return tid::Bool;
        }
        if (op == Tok::Tilde) {
            if (e->a->isPoly && t == tid::IntLit) { if (!Finalize(e->a)) return tid::Error; t = e->a->type; }
            if (!types_.IsInteger(t) && !IsFlagsEnum(t)) {
                Err(DiagCode::InvalidOperands, e->loc, "'~' requires an integer or flags enum but operand is '" + TN(t) + "'");
                return tid::Error;
            }
            return t;
        }
        // unary + / -
        if (e->a->isPoly) {
            ExprP leaf = std::move(e->a);
            if (op == Tok::Minus) {
                if (leaf->type == tid::IntLit) { leaf->constValue = -leaf->constValue; leaf->ival = static_cast<uint64_t>(leaf->constValue); }
                else { leaf->fval = -leaf->fval; leaf->f32val = -leaf->f32val; }
            }
            TypeId lt = leaf->type;
            e = std::move(leaf);
            return lt;
        }
        if (!types_.IsNumeric(t)) {
            Err(DiagCode::InvalidOperands, e->loc, std::string("unary '") + TokName(op) + "' requires a numeric operand but operand is '" + TN(t) + "'");
            return tid::Error;
        }
        if (op == Tok::Minus && K(t) == TypeKind::UInt) {
            Err(DiagCode::InvalidOperands, e->loc, "cannot negate unsigned type '" + TN(t) + "'; convert to a signed type first");
            return tid::Error;
        }
        return t;
    }

    TypeId CheckBinary(ExprP& e) {
        Tok op = e->op;
        Check(e->a);
        Check(e->b);
        if (e->a->type == tid::Error || e->b->type == tid::Error) return tid::Error;
        {   // `a == {1, 2, 3}`: the one place a list can be an operand (it takes the array's type in Unify)
            auto isList = [](const Expr& x) { return x.type == tid::VariantLit && x.isPoly && x.index == 5; };
            const bool al = isList(*e->a), bl = isList(*e->b);
            if (al || bl) {
                const Expr& other = al ? *e->b : *e->a;
                const bool eqOp = e->op == Tok::EqEq || e->op == Tok::NotEq;
                const TypeKind ok = other.isPoly ? TypeKind::Void : K(other.type);
                if (!(eqOp && !(al && bl) && (ok == TypeKind::Array || ok == TypeKind::DynArray))) {
                    RejectUntypedList(al ? *e->a : *e->b, "an operand");
                    return tid::Error;
                }
            }
        }
        const SourceLoc loc = e->loc;
        auto opText = [&]() { return std::string("'") + TokName(op) + "'"; };
        if ((e->a->type == tid::VariantLit && IsVariantLike(e->b->type)) || (e->b->type == tid::VariantLit && IsVariantLike(e->a->type))) {
            if (op != Tok::EqEq && op != Tok::NotEq) { Err(DiagCode::InvalidOperands, loc, "operator " + opText() + " is not defined for Option/Result values"); return tid::Error; }
            ExprP& lit = e->a->type == tid::VariantLit ? e->a : e->b;
            if (!Coerce(lit, (e->a->type == tid::VariantLit ? e->b : e->a)->type)) return tid::Error;
        }
        if (K(e->a->type) == TypeKind::Struct || K(e->b->type) == TypeKind::Struct) {
            TypeId st = tid::Error;
            if (TryStructOperator(e, st)) return st;
        }

        if (op == Tok::AndAnd || op == Tok::OrOr) {
            if (e->a->type != tid::Bool || e->b->type != tid::Bool) {
                Err(DiagCode::InvalidOperands, loc, opText() + " requires 'bool' operands but they are '" + TN(e->a->type) + "' and '" + TN(e->b->type) + "'");
                return tid::Error;
            }
            return tid::Bool;
        }
        if (op == Tok::Shl || op == Tok::Shr) {
            if (e->a->isPoly && e->b->isPoly && e->a->type == tid::IntLit && e->b->type == tid::IntLit) {
                if (!FoldBinary(e)) return tid::Error;
                return tid::IntLit;
            }
            if (!Finalize(e->a)) return tid::Error;
            if (e->b->isPoly) { if (e->b->type != tid::IntLit || !RetypePoly(*e->b, tid::I32)) { if (e->b->type != tid::IntLit) Err(DiagCode::InvalidOperands, loc, "shift count must be an integer"); return tid::Error; } }
            if ((!types_.IsInteger(e->a->type) && !IsFlagsEnum(e->a->type)) || !types_.IsInteger(e->b->type)) {
                Err(DiagCode::InvalidOperands, loc, opText() + " requires integer operands but they are '" + TN(e->a->type) + "' and '" + TN(e->b->type) + "'");
                return tid::Error;
            }
            return e->a->type;
        }
        if (op == Tok::Plus && e->a->type == tid::String && e->b->type == tid::String) return tid::String;
        if ((op == Tok::Less || op == Tok::LessEq || op == Tok::Greater || op == Tok::GreaterEq) && e->a->type == tid::String && e->b->type == tid::String) {
            // DesignAdditions AP: `a < b` on strings is `string.Compare(a, b) < 0` (byte-wise lexicographic order, the order Sort uses)
            ExprP call = std::make_unique<Expr>();
            call->kind = EK::Call;
            call->loc = loc;
            call->name = "string.Compare";
            call->isMethod = false;
            call->args.push_back(std::move(e->a));
            call->args.push_back(std::move(e->b));
            const TypeId ct = CheckCall(call, CallCtx::Plain, true);
            call->type = ct;
            e->a = std::move(call);
            e->b = PolyLeaf(loc, false, 0, 0);
            if (ct == tid::Error) return tid::Error;
            if (Unify(e->a, e->b, loc) == tid::Error) return tid::Error;
            return tid::Bool;
        }

        bool isCmp = op == Tok::Less || op == Tok::LessEq || op == Tok::Greater || op == Tok::GreaterEq;
        bool isEq = op == Tok::EqEq || op == Tok::NotEq;
        if ((isCmp || isEq) && e->a->isPoly && e->b->isPoly) {
            if (!Finalize(e->a) || !Finalize(e->b)) return tid::Error;
        }
        TypeId t = Unify(e->a, e->b, loc);
        if (t == tid::Error) return tid::Error;

        if (t == tid::IntLit || t == tid::FloatLit) {   // both poly: fold
            if (!FoldBinary(e)) {
                if (op == Tok::Percent || op == Tok::Amp || op == Tok::Pipe || op == Tok::Caret)
                    Err(DiagCode::InvalidOperands, loc, opText() + " requires integer operands");
                return tid::Error;
            }
            return e->type == tid::Error ? t : e->type;
        }
        if (isEq) {
            if (types_.IsEqualityComparable(t)) return tid::Bool;
            Err(DiagCode::InvalidOperands, loc, "type '" + TN(t) + "' cannot be compared");
            return tid::Error;
        }
        if (isCmp) {
            if (!types_.IsNumeric(t)) {
                Err(DiagCode::InvalidOperands, loc, opText() + " requires numeric operands but they are '" + TN(t) + "'");
                return tid::Error;
            }
            return tid::Bool;
        }
        if (op == Tok::Amp || op == Tok::Pipe || op == Tok::Caret) {
            if (!types_.IsInteger(t) && !IsFlagsEnum(t)) {
                Err(DiagCode::InvalidOperands, loc, opText() + " requires integer or flags-enum operands but they are '" + TN(t) + "'");
                return tid::Error;
            }
            return t;
        }
        if (op == Tok::Percent) {
            if (t == tid::F32 || t == tid::F64) {   // DesignAdditions AQ: `a % b` on floats is `Fmod(a, b)`
                ExprP call = std::make_unique<Expr>();
                call->kind = EK::Call;
                call->loc = loc;
                call->name = "Fmod";
                call->isMethod = false;
                call->args.push_back(std::move(e->a));
                call->args.push_back(std::move(e->b));
                const TypeId ct = CheckCall(call, CallCtx::Plain, true);
                call->type = ct;
                e = std::move(call);
                return ct;
            }
            if (!types_.IsInteger(t)) { Err(DiagCode::InvalidOperands, loc, "'%' requires integer or floating-point operands but they are '" + TN(t) + "'"); return tid::Error; }
            return t;
        }
        if (!types_.IsNumeric(t)) {
            Err(DiagCode::InvalidOperands, loc, opText() + " requires numeric operands but they are '" + TN(t) + "'");
            return tid::Error;
        }
        return t;
    }

    TypeId CheckTupleAssign(ExprP& e) {
        if (e->op != Tok::Assign) { Err(DiagCode::InvalidOperands, e->loc, "a tuple target only supports plain '='"); Check(e->b); return tid::Error; }
        std::vector<TypeId> el;
        bool ok = true;
        for (auto& a : e->a->args) {
            Check(a);
            if (a->type == tid::Error || !CheckAssignable(a, true)) { ok = false; continue; }
            el.push_back(a->type);
        }
        Check(e->b);
        if (!ok || e->b->type == tid::Error) return tid::Error;
        TypeId tt = TupleOf(el);
        if (!Coerce(e->b, tt)) return tid::Error;
        e->a->type = tt;
        e->a->isPoly = false;
        return tt;
    }

    TypeId CheckAssign(ExprP& e) {
        if (e->a->kind == EK::Tuple) return CheckTupleAssign(e);
        Check(e->a);
        if (!CheckAssignable(e->a, true)) { Check(e->b); return tid::Error; }
        TypeId lt = e->a->type;
        if ((K(lt) == TypeKind::Struct && e->op != Tok::Assign) || (e->op == Tok::PercentAssign && (lt == tid::F32 || lt == tid::F64))) {
            // a op= b  ->  a = a op b  (through the operator overload; for floating-point `%=` through Fmod, DesignAdditions AQ)
            ExprP lhsCopy = CloneLvalue(*e->a);
            if (!lhsCopy) { Err(DiagCode::InvalidOperands, e->loc, "compound assignment on a struct or a floating-point '%=' needs a simple target (a variable, field or element with a side-effect-free index)"); Check(e->b); return tid::Error; }
            ExprP bin = std::make_unique<Expr>();
            bin->kind = EK::Binary;
            bin->loc = e->loc;
            bin->op = BaseOp(e->op);
            bin->a = std::move(lhsCopy);
            bin->b = std::move(e->b);
            Check(bin);
            e->op = Tok::Assign;
            e->b = std::move(bin);
            if (e->b->type == tid::Error) return tid::Error;
            if (!Coerce(e->b, lt)) return tid::Error;
            return lt;
        }
        Check(e->b);
        if (e->b->type == tid::Error) return tid::Error;
        if (e->op == Tok::Assign) {
            if (!Coerce(e->b, lt)) return tid::Error;
            if (e->a->kind == EK::Member && e->a->builtin == 41) {
                // m[k] = v: insert or replace. The checked element access  Member(Index(m, MapIdx(m, k)))  is taken apart again.
                ExprP ix = std::move(e->a->a);
                ExprP idx = std::move(ix->b);
                ExprP recv = std::move(idx->a);
                std::vector<ExprP> margs;
                margs.push_back(std::move(idx->args[0]));
                margs.push_back(std::move(e->b));
                e = MakeMapCall(std::move(recv), 33, "$mapset", std::move(margs), tid::Void, e->loc);
                return tid::Void;
            }
            return lt;
        }
        Tok base = BaseOp(e->op);
        if (base == Tok::Shl || base == Tok::Shr) {
            if (!types_.IsInteger(lt)) { Err(DiagCode::InvalidOperands, e->loc, "shift-assign requires an integer variable"); return tid::Error; }
            if (e->b->isPoly) { if (!RetypePoly(*e->b, tid::I32)) return tid::Error; }
            if (!types_.IsInteger(e->b->type)) { Err(DiagCode::InvalidOperands, e->loc, "shift count must be an integer"); return tid::Error; }
            return lt;
        }
        if (!Coerce(e->b, lt)) return tid::Error;
        bool ok = false;
        switch (base) {
            case Tok::Plus: ok = types_.IsNumeric(lt) || lt == tid::String; break;
            case Tok::Minus: case Tok::Star: case Tok::Slash: ok = types_.IsNumeric(lt); break;
            case Tok::Percent: ok = types_.IsInteger(lt); break;
            default: ok = types_.IsInteger(lt) || IsFlagsEnum(lt); break;
        }
        if (!ok) { Err(DiagCode::InvalidOperands, e->loc, std::string("operator '") + TokName(e->op) + "' cannot be applied to '" + TN(lt) + "'"); return tid::Error; }
        return lt;
    }

    TypeId CheckTernary(ExprP& e) {
        RequireBool(e->a, "condition");
        Check(e->b);
        Check(e->c);
        if (e->a->type == tid::Error || e->b->type == tid::Error || e->c->type == tid::Error) return tid::Error;
        if (LiteralLike(*e->b) && LiteralLike(*e->c)) {
            // two untyped numeric literals (or literal ternaries): one common provisional type, so `c ? 1.5 : 2` unifies
            auto isFloat = [&](const Expr& x) { return x.kind == EK::Ternary ? K(x.type) == TypeKind::Float : x.type == tid::FloatLit; };
            auto fitsI32 = [&](const Expr& x) { return x.kind == EK::Ternary ? x.type == tid::I32 : Fits(tid::I32, x.constValue); };
            const bool anyFloat = isFloat(*e->b) || isFloat(*e->c);
            TypeId common = tid::F32;
            if (!anyFloat) common = (fitsI32(*e->b) && fitsI32(*e->c)) ? tid::I32 : tid::I64;
            for (ExprP* br : {&e->b, &e->c}) {
                Expr& x = **br;
                if (x.kind == EK::Ternary) {
                    if (x.type != common && !ApplyLiteralTarget(x, common)) return tid::Error;
                } else {
                    if (x.type == tid::IntLit && anyFloat) MakePolyFloat(x);
                    if (!RetypePoly(x, common)) return tid::Error;
                }
            }
            e->polyBranches = true;
        } else if (e->b->isPoly && e->c->isPoly) {
            if (!Finalize(e->b) || !Finalize(e->c)) return tid::Error;
        }
        TypeId t = Unify(e->b, e->c, e->loc);
        if (t == tid::Error) return t;
        if (t == tid::Void) { Err(DiagCode::TypeMismatch, e->loc, "conditional branches have no value"); return tid::Error; }
        return t;
    }

    // ---- casts -----------------------------------------------------------------------------------------------
    TypeId CheckCast(ExprP& e, TypeId to) {
        if (to == tid::Void) { Err(DiagCode::InvalidCast, e->loc, "cannot convert to 'void'"); return tid::Error; }
        Check(e->a);
        TypeId from = e->a->type;
        if (from == tid::Error) return tid::Error;
        if (e->a->isPoly) {
            TypeKind kt = K(to);
            if (types_.IsNumeric(to) || kt == TypeKind::Enum) {
                TypeId target = kt == TypeKind::Enum ? types_.Get(to).underlying : to;
                if (e->a->type == tid::FloatLit && K(target) != TypeKind::Float) {
                    Err(DiagCode::InvalidCast, e->loc, "cannot convert a floating-point literal to '" + TN(to) + "'");
                    return tid::Error;
                }
                if (!RetypePoly(*e->a, target)) return tid::Error;
                if (kt != TypeKind::Enum) {
                    ExprP leaf = std::move(e->a);
                    SourceLoc l = e->loc;
                    e = std::move(leaf);
                    e->loc = l;
                    return to;
                }
                e->castFrom = target;
                e->implicitCast = false;
                return to;
            }
            if (!Finalize(e->a)) return tid::Error;
            from = e->a->type;
        }
        TypeKind kf = K(from), kt = K(to);
        bool ok = false;
        bool fromNum = kf == TypeKind::Int || kf == TypeKind::UInt || kf == TypeKind::Float;
        bool toNum = kt == TypeKind::Int || kt == TypeKind::UInt || kt == TypeKind::Float;
        if (fromNum && toNum) ok = true;
        else if (kf == TypeKind::Enum && (kt == TypeKind::Int || kt == TypeKind::UInt)) ok = true;
        else if ((kf == TypeKind::Int || kf == TypeKind::UInt) && kt == TypeKind::Enum) ok = true;
        else if (from == to) ok = true;
        if (!ok) {
            Err(DiagCode::InvalidCast, e->loc, "cannot convert '" + TN(from) + "' to '" + TN(to) + "'");
            return tid::Error;
        }
        e->castFrom = from;
        e->implicitCast = false;
        return to;
    }

    // ---- calls --------------------------------------------------------------------------------------------------
    int Rank(const Expr& a, TypeId p) const {
        TypeId at = a.type;
        if (a.isPoly && at == tid::VariantLit) {
            if (a.index == 5) { int total = 0; return InitListRank(a, p, total) ? total : kRankNone; }
            return VariantShapeFits(a, p) ? 0 : kRankNone;
        }
        if (a.isPoly) {
            if (at == tid::IntLit) {
                if (types_.IsInteger(p)) return Fits(p, a.constValue) ? (p == tid::I32 ? 1 : 2) : kRankNone;
                if (K(p) == TypeKind::Float) {
                    int64_t lim = p == tid::F32 ? (static_cast<int64_t>(1) << 24) : (static_cast<int64_t>(1) << 53);
                    return (a.constValue <= lim && a.constValue >= -lim) ? (p == tid::F32 ? 3 : 4) : kRankNone;
                }
                return kRankNone;
            }
            if (p == tid::F32) return 1;
            if (p == tid::F64) return 2;
            return kRankNone;
        }
        if (at == p) return 0;
        if (ImplicitConvertible(at, p)) {
            if (K(at) == TypeKind::Handle && K(p) == TypeKind::Handle) return 5 + HandleDistance(p, at);   // the nearest base wins
            return 5 + (Bits(p) - Bits(at)) / 8;
        }
        if (SpanConv(a, p)) return 6;
        return kRankNone;
    }

    std::string SigText(const std::string& name, const std::vector<TypeId>& params) const {
        std::string s = name + "(";
        for (size_t i = 0; i < params.size(); ++i) { if (i) s += ", "; s += TN(params[i]); }
        return s + ")";
    }

    TypeId CheckBuiltin(ExprP& e, CallCtx ctx) {
        if (ctx != CallCtx::Await) {
            Err(DiagCode::AwaitPosition, e->loc, "'" + e->name + "' can only be used as the operand of 'await'");
            return tid::Error;
        }
        if (e->args.size() != 1) {
            Err(DiagCode::ArgumentCount, e->loc, "'" + e->name + "' takes exactly one argument");
            return tid::Error;
        }
        Check(e->args[0]);
        TypeId at = e->args[0]->type;
        if (at == tid::Error) return tid::Error;
        e->ref = Ref::Builtin;
        if (e->name == "WaitSeconds") {
            e->builtin = 1;
            if (!Coerce(e->args[0], tid::F64)) return tid::Error;
        } else {
            e->builtin = 2;
            if (e->args[0]->isPoly) { if (!RetypePoly(*e->args[0], tid::I32)) return tid::Error; }
            else if (!types_.IsInteger(e->args[0]->type)) {
                Err(DiagCode::TypeMismatch, e->args[0]->loc, "WaitFrames requires an integer frame count");
                return tid::Error;
            }
        }
        return tid::Void;
    }

    bool IndexArg(ExprP& a, const char* what) {
        if (a->type == tid::Error) return false;
        if (a->isPoly && a->type == tid::IntLit) { if (!Finalize(a)) return false; }
        if (!types_.IsInteger(a->type)) {
            Err(DiagCode::TypeMismatch, a->loc, std::string(what) + " must be an integer but is '" + TN(a->type) + "'");
            return false;
        }
        return true;
    }

    // Span member functions: Slice(start) and Slice(start, length). e->builtin = number of arguments.
    TypeId CheckSpanMethod(ExprP& e, CallCtx ctx, TypeId rt) {
        for (auto& a : e->args) Check(a);
        if (ctx != CallCtx::Plain) {
            Err(DiagCode::SpawnTarget, e->loc, "a span member function cannot be spawned or awaited");
            return tid::Error;
        }
        for (auto& a : e->args) if (a->type == tid::Error) return tid::Error;
        if (e->name == "Fill" || e->name == "CopyTo") {   // bulk helpers: Fill(value), source.CopyTo(destination)
            const SpanInfo si = spans_.at(rt);
            if (e->args.size() != 1) {
                Err(DiagCode::ArgumentCount, e->loc, "'" + e->name + "' takes 1 argument but " + std::to_string(e->args.size()) + " were given");
                return tid::Error;
            }
            if (e->name == "Fill") {
                if (si.ro) { Err(DiagCode::TypeMismatch, e->loc, "'" + TN(rt) + "' is read-only; Fill needs a Span<" + TN(si.elem) + ">"); return tid::Error; }
                if (!Coerce(e->args[0], si.elem)) return tid::Error;
            } else if (!Coerce(e->args[0], SpanOf(si.elem, false))) return tid::Error;   // the destination must be writable (an array variable converts)
            e->ref = Ref::SpanMethod;
            e->builtin = e->name == "Fill" ? 10 : 11;
            e->index = static_cast<int32_t>(types_.Slots(si.elem));
            return tid::Void;
        }
        if (e->name != "Slice") {
            Err(DiagCode::UnknownSymbol, e->loc, "'" + TN(rt) + "' has no member function '" + e->name + "'; use Slice(start[, length]), Fill(value) or CopyTo(destination)");
            return tid::Error;
        }
        if (e->args.size() < 1 || e->args.size() > 2) {
            Err(DiagCode::ArgumentCount, e->loc, "'Slice' takes a start and an optional length but " + std::to_string(e->args.size()) + " arguments were given");
            return tid::Error;
        }
        for (auto& a : e->args) if (!IndexArg(a, "a slice bound")) return tid::Error;
        e->ref = Ref::SpanMethod;
        e->builtin = static_cast<int32_t>(e->args.size());
        return rt;
    }

    // Insert / RemoveSwapAt / Reverse / Swap / IndexOf / Contains / Sort / RemoveRange (e->builtin 20..27). The receiver must be an
    // array variable. IndexOf, Contains and Sort work on single-slot elements that have an equality / order: integers, enums,
    // floats and strings. Everything else (Insert, Swap, ...) works on any element type.
    TypeId CheckArrayAlgoMethod(ExprP& e, TypeId rt) {
        const int b = e->builtin;
        const TypeId elem = types_.Get(rt).elem;
        const bool readOnly = b == 24 || b == 25 || b >= 60;                 // IndexOf / Contains leave the array alone
        const bool search = readOnly || b == 29, sort = b == 26;  // Remove(value) searches too
        if (e->a->kind != EK::Ident) {
            Err(DiagCode::TypeMismatch, e->loc, "'" + e->name + "' needs an array variable");
            return tid::Error;
        }
        if (!readOnly && !CheckAssignable(e->a, true)) return tid::Error;
        if (search || sort) {
            const TypeKind ek = K(elem);
            const bool ok = ek == TypeKind::Int || ek == TypeKind::UInt || ek == TypeKind::Enum || ek == TypeKind::Float || ek == TypeKind::String ||
                            (search && ek == TypeKind::Bool);
            if (!ok) {
                Err(DiagCode::TypeMismatch, e->loc, "'" + e->name + "' is not available for elements of type '" + TN(elem) + "' (it needs integers, enums, floats or strings; compare struct elements yourself)");
                return tid::Error;
            }
        }
        if (b >= 60) {   // Sum / Min / Max
            const TypeKind ek = K(elem);
            const bool num = ek == TypeKind::Int || ek == TypeKind::UInt || ek == TypeKind::Float;
            if (!(b == 60 ? num : (num || ek == TypeKind::Enum || ek == TypeKind::String))) {
                Err(DiagCode::TypeMismatch, e->loc, "'" + e->name + "' is not available for elements of type '" + TN(elem) + "' (it needs " + (b == 60 ? "integers or floats" : "integers, enums, floats or strings") + ")");
                return tid::Error;
            }
            if (b == 60 && (ek == TypeKind::Int || ek == TypeKind::UInt)) {
                // summed in 64 bits with overflow checking, then converted back to the element type like an explicit cast
                const TypeId wide = ek == TypeKind::Int ? tid::I64 : tid::U64;
                e->type = wide;
                if (elem != wide) { Wrap(e, elem); e->implicitCast = false; }
            }
            return elem;
        }
        switch (b) {
            case 20: if (!IndexArg(e->args[0], "the insert index") || !Coerce(e->args[1], elem)) return tid::Error; break;
            case 21: if (!IndexArg(e->args[0], "the index")) return tid::Error; break;
            case 23: if (!IndexArg(e->args[0], "an index") || !IndexArg(e->args[1], "an index")) return tid::Error; break;
            case 24: case 25: case 29: if (!Coerce(e->args[0], elem)) return tid::Error; break;
            case 27: if (!IndexArg(e->args[0], "the start index") || !IndexArg(e->args[1], "the count")) return tid::Error; break;
            case 28:   // AddRange(source): any array variable, Span or slice of the same element type, viewed as a read-only span
                if (e->args[0]->type != tid::Error && !Coerce(e->args[0], SpanOf(elem, true))) return tid::Error;
                break;
            default: break;
        }
        return b == 24 ? tid::I32 : (b == 25 || b == 29) ? tid::Bool : tid::Void;
    }

    // Dynamic-array member functions: Resize, Reserve, Add, RemoveAt, Clear (mutating, receiver must be a variable), Clone and
    // Slice (a span over part of the array). e->builtin: 1 Resize, 2 Reserve, 3 Add, 4 RemoveAt, 5 Clear, 6 Clone, 7 Slice;
    // 20..29: see CheckArrayAlgoMethod.
    TypeId CheckArrayMethod(ExprP& e, CallCtx ctx, TypeId rt) {
        for (auto& a : e->args) Check(a);
        if (ctx != CallCtx::Plain) {
            Err(DiagCode::SpawnTarget, e->loc, "an array member function cannot be spawned or awaited");
            return tid::Error;
        }
        for (auto& a : e->args) if (a->type == tid::Error) return tid::Error;
        const std::string& n = e->name;
        size_t want = 1;
        if (n == "Resize") e->builtin = 1;
        else if (n == "Reserve") e->builtin = 2;
        else if (n == "Add") e->builtin = 3;
        else if (n == "RemoveAt") e->builtin = 4;
        else if (n == "Clear") { e->builtin = 5; want = 0; }
        else if (n == "Clone") { e->builtin = 6; want = 0; }
        else if (n == "Slice") { e->builtin = 7; want = 2; }
        else if (n == "Insert") { e->builtin = 20; want = 2; }
        else if (n == "RemoveSwapAt") e->builtin = 21;
        else if (n == "Reverse") { e->builtin = 22; want = 0; }
        else if (n == "Swap") { e->builtin = 23; want = 2; }
        else if (n == "IndexOf") e->builtin = 24;
        else if (n == "Contains") e->builtin = 25;
        else if (n == "Sort") { e->builtin = 26; want = 0; }
        else if (n == "RemoveRange") { e->builtin = 27; want = 2; }
        else if (n == "AddRange") e->builtin = 28;
        else if (n == "Remove") e->builtin = 29;
        else if (n == "Sum") { e->builtin = 60; want = 0; }
        else if (n == "Min") { e->builtin = 61; want = 0; }
        else if (n == "Max") { e->builtin = 62; want = 0; }
        else {
            Err(DiagCode::UnknownSymbol, e->loc, "array '" + TN(rt) + "' has no member function '" + n + "'");
            return tid::Error;
        }
        if (e->args.size() != want) {
            Err(DiagCode::ArgumentCount, e->loc, "'" + n + "' takes " + std::to_string(want) + " argument(s) but " + std::to_string(e->args.size()) + " were given");
            return tid::Error;
        }
        e->ref = Ref::ArrayMethod;
        if (e->builtin >= 20) return CheckArrayAlgoMethod(e, rt);
        if (e->builtin == 6) return rt;
        if (e->builtin == 7) {   // Slice(start, length): a view of part of the array
            if (e->a->kind != EK::Ident) { Err(DiagCode::TypeMismatch, e->loc, "Slice() needs an array variable; a temporary array cannot be viewed"); return tid::Error; }
            for (auto& a : e->args) if (!IndexArg(a, "a slice bound")) return tid::Error;
            return SpanOf(types_.Get(rt).elem, ReadOnlyArrayExpr(*e->a));
        }
        if (!CheckAssignable(e->a, true)) return tid::Error;
        if (e->builtin == 3) {
            if (!Coerce(e->args[0], types_.Get(rt).elem)) return tid::Error;
        } else if (want == 1) {
            ExprP& arg = e->args[0];
            if (arg->isPoly && arg->type == tid::IntLit) { if (!Finalize(arg)) return tid::Error; }
            if (!types_.IsInteger(arg->type)) {
                Err(DiagCode::TypeMismatch, arg->loc, "'" + n + "' expects an integer but got '" + TN(arg->type) + "'");
                return tid::Error;
            }
        }
        return tid::Void;
    }

    // ---- reference arguments (`T&` / `const T&`) ---------------------------------------------------------------------
    // References are implemented as copy-in/copy-out: the callee works on its own copy and the final value of every `T&`
    // parameter is stored back into the argument when the call returns. That is indistinguishable from a true borrow as long
    // as nothing else can touch the argument meanwhile, which the checks below guarantee ("mutable aliasing is restricted").
    struct LvInfo {
        int kind = 0;                 // 1 local, 2 global, 3 extern
        int32_t root = -1;
        uint32_t lo = 0, hi = 0;      // slot interval inside the root variable
        std::vector<std::pair<int, int32_t>> reads;   // variables read by index expressions
    };

    static bool Replayable(const Expr& e) {   // evaluating it twice gives the same result and has no effect
        switch (e.kind) {
            case EK::IntLit: case EK::BoolLit: case EK::Ident: return true;
            case EK::Member: return e.a && Replayable(*e.a);
            case EK::Index: return e.a && e.b && Replayable(*e.a) && Replayable(*e.b);
            case EK::Cast: return e.a && Replayable(*e.a);
            case EK::Unary: return e.op != Tok::PlusPlus && e.op != Tok::MinusMinus && e.a && Replayable(*e.a);
            case EK::Binary: return e.a && e.b && Replayable(*e.a) && Replayable(*e.b);
            default: return false;
        }
    }

    static void CollectReads(const Expr& e, std::vector<std::pair<int, int32_t>>& out) {
        if (e.kind == EK::Ident) {
            if (e.ref == Ref::Local) out.push_back({1, e.index});
            else if (e.ref == Ref::Global) out.push_back({2, e.index});
            else if (e.ref == Ref::Extern) out.push_back({3, e.index});
        }
        if (e.a) CollectReads(*e.a, out);
        if (e.b) CollectReads(*e.b, out);
        if (e.c) CollectReads(*e.c, out);
    }

    bool DescribeLv(const Expr& e, LvInfo& li) {
        if (e.kind == EK::Ident) {
            li.kind = e.ref == Ref::Local ? 1 : e.ref == Ref::Global ? 2 : 3;
            li.root = e.index;
            li.lo = 0;
            li.hi = types_.Slots(e.type);
            return true;
        }
        if (e.kind == EK::Member && e.ref == Ref::Field) {
            if (!DescribeLv(*e.a, li)) return false;
            li.lo += static_cast<uint32_t>(e.constValue);
            li.hi = li.lo + types_.Slots(e.type);
            return true;
        }
        if (e.kind == EK::Index) {
            if (!DescribeLv(*e.a, li)) return false;
            CollectReads(*e.b, li.reads);
            if (K(e.a->type) == TypeKind::DynArray || types_.IsSpan(e.a->type)) { li.hi = li.lo + 1; return true; }   // heap element: the array variable stands for all of it
            if (e.b->kind == EK::IntLit) {
                uint32_t es = types_.Slots(e.type);
                li.lo += static_cast<uint32_t>(e.b->constValue) * es;
                li.hi = li.lo + es;
            } else li.hi = li.lo + types_.Slots(e.a->type);
            return true;
        }
        return false;
    }

    struct PendingRefCheck { int32_t callee; std::vector<int32_t> globals; SourceLoc loc; std::string fname; };
    std::vector<PendingRefCheck> pendingRefChecks_;

    bool CheckRefArgs(ExprP& e, FuncSym& fs, int32_t calleeIdx) {
        bool any = false;
        for (uint8_t r : fs.paramRef) if (r) any = true;
        if (!any) return true;
        std::vector<LvInfo> info(e->args.size());
        std::vector<char> isLv(e->args.size(), 0);
        for (size_t i = 0; i < e->args.size(); ++i) {
            if (!fs.paramRef[i]) continue;
            Expr& a = *e->args[i];
            if (fs.paramRef[i] == 2) {
                if (!Replayable(a)) {
                    const bool mapElem = a.kind == EK::Member && a.builtin == 41;
                    Err(DiagCode::NotAssignable, a.loc, mapElem ? "a map element cannot be bound to a reference parameter; copy it into a variable, pass that, and assign it back"
                                                                 : "an argument bound to a reference parameter must be a variable, field or element with a simple index; compute the index into a variable first");
                    return false;
                }
                if (!CheckAssignable(e->args[i], true)) return false;
            }
            if (IsLvalue(a) && Replayable(a) && DescribeLv(a, info[i])) isLv[i] = 1;
        }
        auto overlap = [](const LvInfo& a, const LvInfo& b) { return a.kind == b.kind && a.root == b.root && a.lo < b.hi && b.lo < a.hi; };
        auto reads = [](const LvInfo& a, const LvInfo& w) {
            for (const auto& r : a.reads) if (r.first == w.kind && r.second == w.root) return true;
            return false;
        };
        for (size_t i = 0; i < e->args.size(); ++i) {
            if (!isLv[i]) continue;
            for (size_t j = i + 1; j < e->args.size(); ++j) {
                if (!isLv[j]) continue;
                const bool mi = fs.paramRef[i] == 2, mj = fs.paramRef[j] == 2;
                if (!mi && !mj) continue;
                if (overlap(info[i], info[j]) || (mi && reads(info[j], info[i])) || (mj && reads(info[i], info[j]))) {
                    Err(DiagCode::InvalidOperands, e->args[j]->loc, "arguments " + std::to_string(i + 1) + " and " + std::to_string(j + 1) + " of '" + fs.name +
                        "' may refer to the same variable, which a reference parameter does not allow");
                    return false;
                }
            }
        }
        PendingRefCheck pc;
        pc.callee = calleeIdx; pc.loc = e->loc; pc.fname = fs.name;
        for (size_t i = 0; i < e->args.size(); ++i) {
            if (!isLv[i]) continue;
            if (info[i].kind >= 2) pc.globals.push_back(info[i].root);
            for (const auto& r : info[i].reads) if (r.first >= 2) pc.globals.push_back(r.second);
        }
        if (!pc.globals.empty()) pendingRefChecks_.push_back(std::move(pc));
        return true;
    }

    // Some(x) / Ok(x) / Ok() / Error(e): typed later by the context that receives the value (see ResolveVariant).
    TypeId CheckVariantCtor(ExprP& e, CallCtx ctx) {
        if (ctx != CallCtx::Plain) { Err(DiagCode::SpawnTarget, e->loc, "'" + e->name + "' builds a value and cannot be spawned or awaited"); return tid::Error; }
        for (auto& a : e->args) Check(a);
        for (auto& a : e->args) if (a->type == tid::Error) return tid::Error;
        const bool ok = e->name == "Ok";
        if (e->args.size() != 1 && !(ok && e->args.empty())) {
            Err(DiagCode::ArgumentCount, e->loc, "'" + e->name + "' takes " + (ok ? "zero or one argument" : "exactly one argument"));
            return tid::Error;
        }
        e->ref = Ref::Variant;
        e->index = e->name == "Some" ? 1 : ok ? 2 : 3;
        e->isPoly = true;
        return tid::VariantLit;
    }

    // option.ValueOr(fallback) / result.ValueOr(fallback)
    TypeId CheckVariantMethod(ExprP& e, CallCtx ctx, TypeId rt, const VariantInfo& vi) {
        for (auto& a : e->args) Check(a);
        if (ctx != CallCtx::Plain) { Err(DiagCode::SpawnTarget, e->loc, "'" + e->name + "' cannot be spawned or awaited"); return tid::Error; }
        if (e->name != "ValueOr") {
            Err(DiagCode::UnknownSymbol, e->loc, "type '" + TN(rt) + "' has no member function '" + e->name + "'; use ValueOr(fallback)");
            return tid::Error;
        }
        if (vi.t == tid::Void) { Err(DiagCode::UnknownSymbol, e->loc, "'" + TN(rt) + "' has no value"); return tid::Error; }
        if (e->args.size() != 1) { Err(DiagCode::ArgumentCount, e->loc, "'ValueOr' takes exactly one argument"); return tid::Error; }
        if (e->args[0]->type == tid::Error || !Coerce(e->args[0], vi.t)) return tid::Error;
        e->ref = Ref::VariantGet;
        e->builtin = 1;
        e->index = static_cast<int32_t>(vi.valueSlot);
        return vi.t;
    }

    // ---- named arguments (DesignAdditions AL) ----------------------------------------------------------------------------
    // `F(1, c: 3)`: the parser keeps the names beside the arguments (Expr::argNames). A call that supports them (a script
    // function or a struct construction) matches them against the parameters and marks them `consumed`; every other kind of
    // call (natives, member calls, conversions, Some/Ok/Error, WaitSeconds ...) never looks at them, so the wrapper below
    // reports them instead of silently ignoring them. The names are moved out of the expression, so nothing later sees them.
    struct NamedCall { std::vector<std::string>* names = nullptr; std::vector<SourceLoc>* locs = nullptr; bool consumed = false; };
    NamedCall* named_ = nullptr;

    // Maps argument k to a parameter index: leading positional arguments take the parameters in order, each named one must
    // name a later parameter than the previous argument (so evaluation order is always parameter order), and every parameter
    // left out must have a default value (those are the parameters from `minArgs` on).
    static bool MapNamedArgs(const NamedCall& nc, const std::vector<std::string>& paramNames, size_t minArgs, std::vector<uint32_t>& map, std::string& why) {
        const std::vector<std::string>& names = *nc.names;
        const size_t nargs = names.size(), np = paramNames.size();
        size_t npos = 0;
        while (npos < nargs && names[npos].empty()) ++npos;
        if (npos > np) { why = "too many arguments"; return false; }
        std::vector<bool> given(np, false);
        for (size_t k = 0; k < npos; ++k) { map[k] = static_cast<uint32_t>(k); given[k] = true; }
        size_t next = npos;
        for (size_t k = npos; k < nargs; ++k) {
            if (names[k].empty()) { why = "a positional argument cannot follow a named argument"; return false; }
            size_t j = np;
            for (size_t i = 0; i < np; ++i) if (!paramNames[i].empty() && paramNames[i] == names[k]) { j = i; break; }
            if (j == np) { why = "there is no parameter named '" + names[k] + "'"; return false; }
            if (j < npos) { why = "parameter '" + names[k] + "' is already given by position"; return false; }
            if (j + 1 == next) { why = "parameter '" + names[k] + "' is given twice"; return false; }
            if (j < next) { why = "'" + names[k] + "' must come after '" + paramNames[next - 1] + "': named arguments follow the order of the parameters"; return false; }
            map[k] = static_cast<uint32_t>(j);
            given[j] = true;
            next = j + 1;
        }
        for (size_t j = 0; j < np; ++j)
            if (!given[j] && j < minArgs) { why = "missing argument for parameter '" + (paramNames[j].empty() ? "#" + std::to_string(j + 1) : paramNames[j]) + "'"; return false; }
        return true;
    }


    // ---- explicit type arguments, dotted groups, callbacks, native defaults -----------------------------------------
    bool groupOk_ = false;   // the member expression being checked may be a group (the receiver of a dotted member call)

    static std::string TypeArgText(const TypeSyntax& ts) {
        std::string s = ts.name;
        if (!ts.args.empty()) {
            s += "<";
            for (size_t i = 0; i < ts.args.size(); ++i) s += (i ? ", " : "") + TypeArgText(ts.args[i]);
            s += ">";
        }
        if (ts.isDynArray) s += "[]";
        return s;
    }

    // `F<Door>(...)` / `h.As<Door>()`: the call resolves to the native registered under the mangled name "F<Door>" (type arguments
    // spelled as written, separated by ", "). `prefixes` are the candidate owners ("" for a free call, "Entity<Door>." ... for a
    // member call). On success `out` is the name to look up.
    bool ApplyTypeArgs(ExprP& e, const std::string& base, const std::vector<std::string>& prefixes, std::string& out) {
        auto known = [&](const std::string& n) {
            for (const auto& p : prefixes) if (nativesByName_.count(p + n) || funcsByName_.count(p + n)) return true;
            return false;
        };
        auto forms = [&]() {
            std::set<std::string> f;
            for (const auto& p : prefixes) {
                const std::string pre = p + base + "<";
                for (const auto& kv : nativesByName_) if (kv.first.compare(0, pre.size(), pre) == 0) f.insert(kv.first.substr(p.size()));
            }
            std::string r;
            for (const auto& x : f) r += (r.empty() ? "" : ", ") + x;
            return r;
        };
        out = base;
        if (e->typeArgs.empty()) {
            if (known(base)) return true;
            const std::string f = forms();
            if (f.empty()) return true;   // not a typed native at all: reported by the caller
            Err(DiagCode::UnknownSymbol, e->loc, "'" + base + "' needs explicit type arguments", {"available: " + f, "write the type in angle brackets, e.g. " + f.substr(0, f.find(", "))});
            return false;
        }
        std::string m = base + "<";
        for (size_t i = 0; i < e->typeArgs.size(); ++i) m += (i ? ", " : "") + TypeArgText(e->typeArgs[i]);
        m += ">";
        if (known(m)) { out = m; e->typeArgs.clear(); return true; }
        const std::string f = forms();
        Err(DiagCode::UnknownSymbol, e->loc, "'" + base + "' has no form '" + m.substr(base.size()) + "'",
            {f.empty() ? "'" + base + "' does not take type arguments" : "available: " + f});
        return false;
    }

    // Segments that follow `path` in the dotted native members of handle type `t` and its bases ("OnOpen" -> Subscribe, Unsubscribe).
    std::vector<std::string> GroupMembers(TypeId t, const std::string& path) const {
        std::vector<std::string> out;
        std::set<std::string> seen;
        for (TypeId c = t; c != tid::Error && seen.size() < 4096; c = types_.Get(c).base) {
            const std::string pre = TN(c) + "." + (path.empty() ? std::string() : path + ".");
            for (const NativeFunction& nf : reg_.natives) {
                if (nf.name.compare(0, pre.size(), pre) != 0) continue;
                std::string rest = nf.name.substr(pre.size());
                const size_t dot = rest.find('.');
                const bool group = dot != std::string::npos;
                if (group) rest = rest.substr(0, dot);
                const size_t lt = rest.find('<');
                if (lt != std::string::npos) rest = rest.substr(0, lt);
                const std::string key = (group ? "G:" : "M:") + rest;
                if (seen.insert(key).second) out.push_back(group ? rest + ".*" : rest);
            }
        }
        return out;
    }

    // `h.Group` (e->a is the handle, or a group node): marks the node as a group when `h`'s type has dotted natives under that path.
    TypeId CheckHandleGroup(ExprP& e, TypeId t, bool groupOk) {
        const std::string path = e->a->ref == Ref::Group ? e->a->str + "." + e->name : e->name;
        const std::vector<std::string> mem = GroupMembers(t, path);
        std::string list;
        for (const auto& m : mem) list += (list.empty() ? "" : ", ") + m;
        if (mem.empty()) {
            const std::vector<std::string> top = GroupMembers(t, std::string());
            std::string tl;
            for (const auto& m : top) tl += (tl.empty() ? "" : ", ") + m;
            Err(DiagCode::UnknownSymbol, e->loc, "type '" + TN(t) + "' has no member '" + path + "'", {tl.empty() ? "handle types have no fields" : "members: " + tl});
            return tid::Error;
        }
        if (!groupOk) {
            Err(DiagCode::UnknownSymbol, e->loc, "'" + path + "' is a group of members of '" + TN(t) + "', not a value; call one of its members: " + list);
            return tid::Error;
        }
        e->ref = Ref::Group;
        e->str = path;
        return t;
    }

    // A function name written as an argument; only a native callback parameter accepts it (resolved after overload selection).
    static bool IsCallbackArg(const Expr& a) { return a.kind == EK::Ident && a.ref == Ref::Function && a.index == -1; }

    TypeId CheckArg(ExprP& a) {
        if (a->kind == EK::Ident && FindLocal(a->name) < 0 && !globalByName_.count(a->name) && funcsByName_.count(a->name) && !nativesByName_.count(a->name)
            && types_.Find(a->name) == tid::Error) {
            a->ref = Ref::Function;
            a->index = -1;
            a->type = types_.AddCallback();
            return a->type;
        }
        return Check(a);
    }

    // The script function `name` that fits one of the accepted callback signatures: its index in out_.funcs, or -1 (with `why`).
    // A handler may take a base of the handle the host passes (`Entity` for a callback with `Entity<Door>`), never a derived type.
    int32_t MatchCallback(const std::string& name, const std::vector<CallbackSig>& sigs, std::string& why) {
        std::string accepted;
        for (const auto& sg : sigs) accepted += (accepted.empty() ? "" : ", ") + sg.Text();
        auto it = funcsByName_.find(name);
        int32_t found = -1;
        int count = 0;
        if (it != funcsByName_.end()) {
            for (int32_t fi : it->second) {
                const FuncSym& fs = out_.funcs[static_cast<size_t>(fi)];
                bool fits = false;
                for (const CallbackSig& sg : sigs) {
                    if (sg.params.size() != fs.params.size()) continue;
                    const TypeId rt = sg.ret == "void" ? tid::Void : ResolveNativeTypeName(sg.ret);
                    if (rt == tid::Error || rt != fs.ret) continue;
                    bool ok = true;
                    for (size_t i = 0; i < fs.params.size() && ok; ++i) {
                        const TypeId sp = ResolveNativeTypeName(sg.params[i]), fp = fs.params[i];
                        if (fs.paramRef[i] || sp == tid::Error) { ok = false; break; }
                        ok = sp == fp || (K(sp) == TypeKind::Handle && K(fp) == TypeKind::Handle && types_.IsHandleBase(fp, sp));
                    }
                    if (ok) { fits = true; break; }
                }
                if (fits) { if (found < 0) found = fi; ++count; }
            }
        }
        if (found < 0) { why = "'" + name + "' has no overload with an accepted callback signature; accepted: " + accepted; return -1; }
        if (count > 1) { why = "'" + name + "' is ambiguous as a callback: several overloads fit " + accepted; return -1; }
        return found;
    }

    static void SetLocs(Expr& e, const SourceLoc& l) {
        e.loc = l;
        if (e.a) SetLocs(*e.a, l);
        if (e.b) SetLocs(*e.b, l);
        if (e.c) SetLocs(*e.c, l);
        for (auto& x : e.args) SetLocs(*x, l);
    }

    // The default value of native parameter `i`, parsed and checked on first use, then cloned into every call that leaves it out.
    ExprP NativeDefault(NativeSig& ns, size_t i, const SourceLoc& loc) {
        const std::string pname = i < ns.names.size() && !ns.names[i].empty() ? "'" + ns.names[i] + "'" : "#" + std::to_string(i + 1);
        if (!ns.defaults[i]) {
            const std::string text = i < ns.fn->paramDefaults.size() ? ns.fn->paramDefaults[i] : std::string();
            if (text.empty()) { Err(DiagCode::ArgumentCount, loc, "missing argument for parameter " + pname + " of '" + ns.fn->name + "'"); return nullptr; }
            DiagSink tmp;
            ExprP ex = ParseExpressionText(text, tmp);
            if (!ex || tmp.HasErrors()) { Err(DiagCode::InvalidDeclaration, loc, "the default value '" + text + "' of parameter " + pname + " of native '" + ns.fn->name + "' is not a valid expression"); return nullptr; }
            SetLocs(*ex, loc);
            FuncSym* const savedCur = cur_;
            const bool savedInit = inInit_;
            auto savedScopes = std::move(scopes_);
            const Expr* const savedAwait = allowedAwait_;
            cur_ = nullptr; inInit_ = true; scopes_.clear(); allowedAwait_ = nullptr;
            bool ok = true;
            Check(ex);
            if (ex->type == tid::Error || !Coerce(ex, ns.params[i])) ok = false;
            else if (!IsDefaultConstant(*ex)) { Err(DiagCode::InvalidDeclaration, loc, "the default value '" + text + "' of parameter " + pname + " of native '" + ns.fn->name + "' must be a constant expression"); ok = false; }
            cur_ = savedCur; inInit_ = savedInit; scopes_ = std::move(savedScopes); allowedAwait_ = savedAwait;
            if (!ok) return nullptr;
            ns.defaults[i] = std::shared_ptr<const Expr>(std::move(ex));
        }
        return CloneChecked(*ns.defaults[i]);
    }

    TypeId CheckCall(ExprP& e, CallCtx ctx, bool argsChecked = false) {
        std::vector<std::string> names;
        std::vector<SourceLoc> locs;
        NamedCall nc;
        NamedCall* const saved = named_;
        named_ = nullptr;
        if (!e->argNames.empty()) {
            names = std::move(e->argNames);
            locs = std::move(e->argNameLocs);
            e->argNames.clear();
            e->argNameLocs.clear();
            nc.names = &names;
            nc.locs = &locs;
            named_ = &nc;
        }
        const bool wasMethod = e->isMethod;
        const TypeId r = CheckCallCore(e, ctx, argsChecked);
        named_ = saved;
        if (nc.names && !nc.consumed && r != tid::Error) {
            size_t k = 0;
            while (k < names.size() && names[k].empty()) ++k;
            if (k < names.size() && wasMethod && e->isMethod)
                Err(DiagCode::ArgumentCount, k < locs.size() ? locs[k] : e->loc, "named arguments are only supported in calls to script functions and native functions, not in member calls of this kind ('" + e->name + "')");
            else
                Err(DiagCode::ArgumentCount, k < locs.size() ? locs[k] : e->loc, "named arguments are only supported in calls to script functions, native functions and struct constructions; '" + e->name + "' takes positional arguments");
            return tid::Error;
        }
        return r;
    }

    // One hole of an interpolated string (`$"hp={hp}"`, DesignAdditions AW); the lexer wrote it as `$str(expr)`.
    // string -> itself; bool / integers / floats -> ToString(x); enum -> its enumerator name (the raw number for a value outside the enum),
    // written as a chain of `int64(x) == value ? "Name" : ...` over a clone of the (side-effect free) path.
    TypeId CheckInterpolationHole(ExprP& e, CallCtx ctx) {
        if (e->args.size() != 1) { for (auto& a : e->args) Check(a); Err(DiagCode::ArgumentCount, e->loc, "an interpolation hole holds exactly one expression"); return tid::Error; }
        Check(e->args[0]);
        if (e->args[0]->type == tid::Error || !Finalize(e->args[0])) return tid::Error;
        const TypeId t = e->args[0]->type;
        const TypeKind k = K(t);
        if (t == tid::String) {
            ExprP inner = std::move(e->args[0]);
            e = std::move(inner);
            return e->type;
        }
        if (k == TypeKind::Bool || k == TypeKind::Int || k == TypeKind::UInt || k == TypeKind::Float) {
            e->name = "ToString";
            return CheckCallCore(e, ctx, true);
        }
        if (k == TypeKind::Enum) {
            const auto& names = types_.Get(t).enumerators;
            if (!IsStablePath(*e->args[0])) {
                Err(DiagCode::InvalidDeclaration, e->args[0]->loc, "an enum value in an interpolated string must be a variable, field or element with a constant index",
                    {"store the value in a local variable first: 'auto s = " + std::string("Expr") + "; $\"{s}\"'"});
                return tid::Error;
            }
            if (names.size() > 64) {
                Err(DiagCode::InvalidDeclaration, e->args[0]->loc, "enum '" + TN(t) + "' has too many enumerators to interpolate; use a 'switch'");
                return tid::Error;
            }
            const SourceLoc loc = e->loc;
            const Expr& path = *e->args[0];
            auto asInt = [&]() {
                ExprP c = NewExpr(EK::Call, loc);
                c->name = "int64";
                c->args.push_back(ClonePath(path));
                return c;
            };
            ExprP chain = NewExpr(EK::Call, loc);   // the value outside every enumerator: its number
            chain->name = "ToString";
            chain->args.push_back(asInt());
            for (size_t i = names.size(); i-- > 0;) {
                ExprP lit = NewExpr(EK::IntLit, loc);
                lit->ival = static_cast<uint64_t>(names[i].value);
                ExprP cond = NewExpr(EK::Binary, loc);
                cond->op = Tok::EqEq;
                cond->a = asInt();
                if (names[i].value < 0) {   // negative enumerator: write it as a unary minus on the magnitude
                    lit->ival = static_cast<uint64_t>(-names[i].value);
                    ExprP neg = NewExpr(EK::Unary, loc);
                    neg->op = Tok::Minus;
                    neg->a = std::move(lit);
                    cond->b = std::move(neg);
                } else cond->b = std::move(lit);
                ExprP name = NewExpr(EK::StringLit, loc);
                name->str = names[i].name;
                ExprP tern = NewExpr(EK::Ternary, loc);
                tern->a = std::move(cond);
                tern->b = std::move(name);
                tern->c = std::move(chain);
                chain = std::move(tern);
            }
            e = std::move(chain);
            return Check(e);
        }
        Err(DiagCode::TypeMismatch, e->args[0]->loc, "cannot interpolate a value of type '" + TN(t) + "'; only strings, bool, numbers and enums can be written in '{...}'",
            {"build the text yourself, e.g. with '+' and ToString on the fields"});
        return tid::Error;
    }

    TypeId CheckCallCore(ExprP& e, CallCtx ctx, bool argsChecked) {
        if (!e->isMethod && e->name == "$str") return CheckInterpolationHole(e, ctx);
        std::vector<std::string> lookupNames;   // the native names a call may resolve to (a member call: one per level of the receiver's base chain)
        bool wasMethodCall = false;
        if (e->isMethod) {
            groupOk_ = e->a->kind == EK::Member;
            Check(e->a);
            groupOk_ = false;
            TypeId rt = e->a->type;
            if (rt == tid::Error) { for (auto& a : e->args) Check(a); return tid::Error; }
            std::string mname = e->name;
            if (e->a->ref == Ref::Group) {   // h.Group.Name(args): the receiver is the handle, the member is "Group.Name"
                mname = e->a->str + "." + e->name;
                while (e->a->ref == Ref::Group) { ExprP inner = std::move(e->a->a); e->a = std::move(inner); }
            }
            if (RejectUntypedList(*e->a, "used with a member call")) { for (auto& a : e->args) Check(a); return tid::Error; }
            if (types_.IsMap(rt)) return CheckMapMethod(e, ctx, rt);
            if (K(rt) == TypeKind::DynArray && (e->name == "Fill" || e->name == "CopyTo")) {   // bulk helpers borrow a span of the array variable
                if (e->a->kind != EK::Ident) {
                    Err(DiagCode::TypeMismatch, e->loc, "'" + e->name + "' needs an array variable; a temporary array cannot be viewed");
                    for (auto& a : e->args) Check(a);
                    return tid::Error;
                }
                const TypeId st = SpanOf(types_.Get(rt).elem, ReadOnlyArrayExpr(*e->a));
                if (!Coerce(e->a, st)) { for (auto& a : e->args) Check(a); return tid::Error; }
                return CheckSpanMethod(e, ctx, st);
            }
            if (K(rt) == TypeKind::DynArray) return CheckArrayMethod(e, ctx, rt);
            if (spans_.count(rt)) return CheckSpanMethod(e, ctx, rt);
            if (const VariantInfo* vi = VariantOf(rt)) return CheckVariantMethod(e, ctx, rt, *vi);
            if (rt == tid::String && !nativesByName_.count("string." + e->name)) {
                Err(DiagCode::UnknownSymbol, e->loc, "type 'string' has no member function '" + e->name + "'; available: Contains, StartsWith, EndsWith, IndexOf, LastIndexOf, Substring, ToUpper, ToLower, Trim, TrimStart, TrimEnd, Replace (and Length, s[i])");
                for (auto& a : e->args) Check(a);
                return tid::Error;
            }
            if (K(rt) == TypeKind::Task) {   // task.Cancel(): cancels the task and its children (running their defer blocks); a finished task is ignored
                for (auto& a : e->args) Check(a);
                if (ctx != CallCtx::Plain) { Err(DiagCode::SpawnTarget, e->loc, "'" + e->name + "' cannot be spawned or awaited"); return tid::Error; }
                if (e->name != "Cancel" || !e->args.empty()) {
                    Err(DiagCode::UnknownSymbol, e->loc, "type '" + TN(rt) + "' has no member function '" + e->name + "'; use Cancel()");
                    return tid::Error;
                }
                e->ref = Ref::TaskCancel;
                return tid::Void;
            }
            if (K(rt) != TypeKind::Handle && rt != tid::String) {
                Err(DiagCode::UnknownSymbol, e->loc, "type '" + TN(rt) + "' has no member function '" + e->name + "'");
                for (auto& a : e->args) Check(a);
                return tid::Error;
            }
            std::vector<std::string> prefixes;
            for (TypeId t = rt; t != tid::Error && prefixes.size() < 64; t = types_.Get(t).base) prefixes.push_back(TN(t) + ".");
            std::string callName;
            if (!ApplyTypeArgs(e, mname, prefixes, callName)) { for (auto& a : e->args) Check(a); return tid::Error; }
            for (const std::string& p : prefixes) lookupNames.push_back(p + callName);
            e->name = lookupNames.front();
            for (const std::string& n : lookupNames) if (nativesByName_.count(n)) { e->name = n; break; }
            wasMethodCall = true;
            e->args.insert(e->args.begin(), std::move(e->a));
            e->isMethod = false;
            if (named_) {   // the receiver is the first (unnamed) argument
                named_->names->insert(named_->names->begin(), std::string());
                named_->locs->insert(named_->locs->begin(), e->loc);
            }
            for (size_t i = 1; i < e->args.size(); ++i) CheckArg(e->args[i]);
        } else {
            {
                std::string callName;
                if (!ApplyTypeArgs(e, e->name, std::vector<std::string>{std::string()}, callName)) { for (auto& a : e->args) Check(a); return tid::Error; }
                e->name = callName;
            }
            TypeId ct = types_.Find(e->name);
            if (ct == tid::Error && (e->name == "Some" || e->name == "Ok" || e->name == "Error") &&
                !funcsByName_.count(e->name) && !nativesByName_.count(e->name))
                return CheckVariantCtor(e, ctx);
            if (ct != tid::Error && K(ct) == TypeKind::Struct && !funcsByName_.count(e->name) && !nativesByName_.count(e->name)) {
                if (ctx != CallCtx::Plain) {
                    Err(DiagCode::SpawnTarget, e->loc, "a struct construction cannot be spawned or awaited");
                    return tid::Error;
                }
                const TypeDesc& sd = types_.Get(ct);
                for (auto& a : e->args) Check(a);
                for (auto& a : e->args) if (a->type == tid::Error) return tid::Error;
                if (named_ && e->args.size() <= sd.fields.size()) {
                    // `V(x: 1, y: 2)` / `V(y: 2)` (DesignAdditions AM): names select fields in declaration order; fields left out
                    // are zero-initialised (a nameless `T()` node), so every later pass still sees one argument per field.
                    const std::vector<std::string>& nm = *named_->names;
                    const std::vector<SourceLoc>& lc = *named_->locs;
                    const size_t nf = sd.fields.size(), nargs = e->args.size();
                    std::vector<ExprP> full(nf);
                    size_t npos = 0;
                    while (npos < nargs && nm[npos].empty()) ++npos;
                    for (size_t k = 0; k < npos; ++k) full[k] = std::move(e->args[k]);
                    size_t next = npos;
                    for (size_t k = npos; k < nargs; ++k) {
                        const SourceLoc at = k < lc.size() ? lc[k] : e->loc;
                        if (nm[k].empty()) { Err(DiagCode::ArgumentCount, e->loc, "a positional argument cannot follow a named argument"); return tid::Error; }
                        size_t j = nf;
                        for (size_t i = 0; i < nf; ++i) if (sd.fields[i].name == nm[k]) { j = i; break; }
                        if (j == nf) { Err(DiagCode::ArgumentCount, at, "struct '" + sd.name + "' has no field named '" + nm[k] + "'"); return tid::Error; }
                        if (j < npos) { Err(DiagCode::ArgumentCount, at, "named arguments follow the order of the fields: field '" + nm[k] + "' is already given by position"); return tid::Error; }
                        if (j + 1 == next) { Err(DiagCode::ArgumentCount, at, "named arguments follow the order of the fields: field '" + nm[k] + "' is given twice"); return tid::Error; }
                        if (j < next) { Err(DiagCode::ArgumentCount, at, "named arguments follow the order of the fields: '" + nm[k] + "' must come before '" + sd.fields[next - 1].name + "' in the declaration of '" + sd.name + "'"); return tid::Error; }
                        full[j] = std::move(e->args[k]);
                        next = j + 1;
                    }
                    named_->consumed = true;
                    for (size_t i = 0; i < nf; ++i) {
                        if (full[i]) continue;
                        ExprP z = std::make_unique<Expr>();
                        z->kind = EK::Call; z->loc = e->loc; z->name = TN(sd.fields[i].type);
                        z->ref = Ref::StructCtor; z->index = static_cast<int32_t>(sd.fields[i].type); z->type = sd.fields[i].type;
                        full[i] = std::move(z);
                    }
                    e->args = std::move(full);
                } else if (named_) {
                    named_->consumed = true;   // too many arguments: reported below
                }
                if (!e->args.empty() && e->args.size() != sd.fields.size()) {
                    Err(DiagCode::ArgumentCount, e->loc, "struct '" + sd.name + "' has " + std::to_string(sd.fields.size()) +
                        " fields; construct it with all of them in declaration order, with no arguments to zero-initialise, or name the ones to set: " + sd.name + "(" + (sd.fields.empty() ? std::string() : sd.fields[0].name + ": ...") + ")");
                    return tid::Error;
                }
                for (size_t i = 0; i < e->args.size(); ++i)
                    if (!Coerce(e->args[i], sd.fields[i].type)) return tid::Error;
                e->ref = Ref::StructCtor;
                e->index = static_cast<int32_t>(ct);
                return ct;
            }
            if (ct != tid::Error && ct != tid::Void && K(ct) != TypeKind::Handle && !funcsByName_.count(e->name) &&
                !nativesByName_.count(e->name)) {
                if (ctx != CallCtx::Plain) {
                    Err(DiagCode::SpawnTarget, e->loc, "a conversion cannot be spawned or awaited");
                    return tid::Error;
                }
                if (e->args.size() != 1) {
                    Err(DiagCode::ArgumentCount, e->loc, "conversion to '" + e->name + "' takes exactly one argument");
                    return tid::Error;
                }
                e->kind = EK::Cast;
                e->a = std::move(e->args[0]);
                e->args.clear();
                return CheckCast(e, ct);
            }
            if (!funcsByName_.count(e->name) && !nativesByName_.count(e->name) &&
                (e->name == "WaitSeconds" || e->name == "WaitFrames"))
                return CheckBuiltin(e, ctx);
            if (!argsChecked) for (auto& a : e->args) CheckArg(a);
        }
        for (auto& a : e->args) if (a->type == tid::Error) return tid::Error;
        if (lookupNames.empty()) lookupNames.push_back(e->name);

        struct Cand { bool native; int32_t idx; int total; std::vector<uint32_t> map; };   // map: parameter index of every argument
        std::vector<Cand> cands;
        std::vector<std::string> arityNotes;
        bool anyByName = false;
        auto consider = [&](bool native, int32_t idx, const std::vector<TypeId>& params, const std::string& name, const std::vector<uint8_t>* refs = nullptr, size_t minArgs = SIZE_MAX, const FunctionDecl* fdecl = nullptr) {
            anyByName = true;
            if (minArgs > params.size()) minArgs = params.size();
            std::vector<uint32_t> map(e->args.size());
            if (named_) {
                std::string why;
                std::vector<std::string> pnames;
                if (native) pnames = nativeSigs_[static_cast<size_t>(idx)].names;
                else if (fdecl) for (const auto& pp : fdecl->params) pnames.push_back(pp.name);
                bool anyName = false;
                for (const auto& pn : pnames) if (!pn.empty()) anyName = true;
                if (!anyName) { arityNotes.push_back("candidate: " + SigText(name, params) + " - native functions have no parameter names"); return; }
                pnames.resize(params.size());
                if (!MapNamedArgs(*named_, pnames, minArgs, map, why)) { arityNotes.push_back("candidate: " + SigText(name, params) + " - " + why); return; }
            } else {
                if (e->args.size() > params.size() || e->args.size() < minArgs) { arityNotes.push_back("candidate: " + SigText(name, params)); return; }
                for (size_t i = 0; i < map.size(); ++i) map[i] = static_cast<uint32_t>(i);
            }
            int total = 0;
            for (size_t i = 0; i < e->args.size(); ++i) {
                const size_t pi = map[i];
                int r = Rank(*e->args[i], params[pi]);
                if (refs && (*refs)[pi] == 2 && r < kRankNone) {   // `T&` binds a variable of exactly type T
                    if (!IsLvalue(*e->args[i]) || e->args[i]->type != params[pi] || e->args[i]->isPoly) {
                        arityNotes.push_back("candidate: " + SigText(name, params) + " - argument " + std::to_string(i + 1) + " must be a variable of type '" + TN(params[pi]) + "' to bind to the reference parameter");
                        return;
                    }
                }
                if (K(params[pi]) == TypeKind::Callback) {   // a callback parameter takes the name of a script function with an accepted signature
                    const Expr& ca = *e->args[i];
                    if (!native || !IsCallbackArg(ca)) { arityNotes.push_back("candidate: " + SigText(name, params) + " - argument " + std::to_string(i + 1) + " must be the name of a script function or coroutine"); return; }
                    std::string why;
                    if (MatchCallback(ca.name, nativeSigs_[static_cast<size_t>(idx)].callbacks[pi], why) < 0) { arityNotes.push_back("candidate: " + SigText(name, params) + " - argument " + std::to_string(i + 1) + ": " + why); return; }
                    continue;
                }
                if (r >= kRankNone) { arityNotes.push_back("candidate: " + SigText(name, params)); return; }
                total += r;
            }
            cands.push_back({native, idx, total, std::move(map)});
        };
        auto fit = funcsByName_.find(e->name);
        if (fit != funcsByName_.end())
            for (int32_t i : fit->second) consider(false, i, out_.funcs[static_cast<size_t>(i)].params, e->name, &out_.funcs[static_cast<size_t>(i)].paramRef, out_.funcs[static_cast<size_t>(i)].minArgs, out_.funcs[static_cast<size_t>(i)].decl);
        for (const std::string& ln : lookupNames) {
            auto nit = nativesByName_.find(ln);
            if (nit != nativesByName_.end())
                for (int32_t i : nit->second) consider(true, i, nativeSigs_[static_cast<size_t>(i)].params, ln, nullptr, nativeSigs_[static_cast<size_t>(i)].minArgs);
        }

        if (!anyByName) {
            if (wasMethodCall) {
                const std::string recv = TN(e->args[0]->type);
                const std::string shown = e->name.size() > recv.size() + 1 ? e->name.substr(recv.size() + 1) : e->name;
                Err(DiagCode::UnknownSymbol, e->loc, "type '" + recv + "' has no member function '" + shown + "'");
            } else {
                std::string why;   // a native of this name exists but was left out because one of its types is not registered
                for (const std::string& ln : lookupNames) {
                    auto ex = excludedByName_.find(ln);
                    if (ex != excludedByName_.end() && !ex->second.empty()) { why = ex->second.front(); break; }
                }
                Err(DiagCode::UnknownSymbol, e->loc, "unknown function '" + e->name + "'" + (why.empty() ? std::string() : " (" + why + ")"));
            }
            return tid::Error;
        }
        if (cands.empty()) {
            std::string given;
            for (size_t i = 0; i < e->args.size(); ++i) {
                if (i) given += ", ";
                if (named_ && !(*named_->names)[i].empty()) given += (*named_->names)[i] + ": ";
                const Expr& ga = *e->args[i];
                given += IsCallbackArg(ga) ? ga.name : (ga.isPoly && ga.type == tid::VariantLit) ? std::string(ga.index == 5 ? "{...}" : ga.index == 4 ? "(...)" : VariantCtorName(ga.index)) : TN(ga.type);
            }
            for (const auto& a : e->args) if (IsCallbackArg(*a)) { arityNotes.push_back("a function name can only be passed to a native callback parameter"); break; }
            Err(DiagCode::InvalidOverload, e->loc, "no overload of '" + e->name + "' matches argument types (" + given + ")", arityNotes);
            return tid::Error;
        }
        size_t best = 0;
        for (size_t i = 1; i < cands.size(); ++i) if (cands[i].total < cands[best].total) best = i;
        for (size_t i = 0; i < cands.size(); ++i) {
            if (i != best && cands[i].total == cands[best].total) {
                std::vector<std::string> notes;
                for (const auto& c : cands) if (c.total == cands[best].total)
                    notes.push_back("candidate: " + (c.native ? SigText(e->name, nativeSigs_[static_cast<size_t>(c.idx)].params) : SigText(e->name, out_.funcs[static_cast<size_t>(c.idx)].params)));
                Err(DiagCode::AmbiguousOverload, e->loc, "call to '" + e->name + "' is ambiguous", notes);
                return tid::Error;
            }
        }
        const Cand& c = cands[best];
        const std::vector<TypeId>& params = c.native ? nativeSigs_[static_cast<size_t>(c.idx)].params : out_.funcs[static_cast<size_t>(c.idx)].params;
        if (c.native) {   // callback arguments become the index of the chosen handler function
            const NativeSig& ns0 = nativeSigs_[static_cast<size_t>(c.idx)];
            for (size_t i = 0; i < e->args.size(); ++i) {
                if (K(params[c.map[i]]) != TypeKind::Callback) continue;
                std::string why;
                const int32_t fi = MatchCallback(e->args[i]->name, ns0.callbacks[c.map[i]], why);
                if (fi < 0) { Err(DiagCode::TypeMismatch, e->args[i]->loc, why); return tid::Error; }
                ExprP lit = std::make_unique<Expr>();
                lit->kind = EK::IntLit; lit->loc = e->args[i]->loc; lit->ival = static_cast<uint64_t>(fi); lit->constValue = fi;
                lit->type = params[c.map[i]];
                e->args[i] = std::move(lit);
            }
        }
        for (size_t i = 0; i < e->args.size(); ++i) if (!Coerce(e->args[i], params[c.map[i]])) return tid::Error;
        if (!c.native) {   // parameters left out (trailing ones, or skipped by named arguments) take the callee's default values
            const FuncSym& callee = out_.funcs[static_cast<size_t>(c.idx)];
            std::vector<ExprP> full(params.size());
            for (size_t i = 0; i < e->args.size(); ++i) full[c.map[i]] = std::move(e->args[i]);   // the mapping is increasing: written order is parameter order
            for (size_t i = 0; i < params.size(); ++i) {
                if (full[i]) continue;
                if (!callee.defaults[i]) return tid::Error;   // its declaration was already diagnosed
                full[i] = CloneChecked(*callee.defaults[i]);
            }
            e->args = std::move(full);
            if (named_) named_->consumed = true;
        }

        if (c.native) {
            NativeSig& ns = nativeSigs_[static_cast<size_t>(c.idx)];
            if (e->args.size() < params.size()) {   // parameters left out (trailing ones, or skipped by named arguments) take the declared defaults
                std::vector<ExprP> full(params.size());
                for (size_t i = 0; i < e->args.size(); ++i) full[c.map[i]] = std::move(e->args[i]);
                for (size_t i = 0; i < params.size(); ++i) {
                    if (full[i]) continue;
                    ExprP d = NativeDefault(ns, i, e->loc);
                    if (!d) return tid::Error;
                    full[i] = std::move(d);
                }
                e->args = std::move(full);
            }
            if (named_) named_->consumed = true;
            if (ns.fn->async) {   // an asynchronous native operation: awaited or spawned, never called directly
                if (ctx == CallCtx::Plain) {
                    Err(DiagCode::CoroutineCallContext, e->loc, "async native '" + e->name + "' must be started with 'spawn' or awaited with 'await'");
                    return tid::Error;
                }
            } else {
                if (ctx == CallCtx::Spawn) { Err(DiagCode::SpawnTarget, e->loc, "only coroutines and async natives can be spawned; '" + e->name + "' is a synchronous native function"); return tid::Error; }
                if (ctx == CallCtx::Await) { Err(DiagCode::TypeMismatch, e->loc, "'await' needs a coroutine call, an async native or a Task value; '" + e->name + "' is a synchronous native function"); return tid::Error; }
            }
            e->ref = Ref::Native;
            e->index = UseNative(c.idx);
            NoteNative(*ns.fn, e->loc);
            return ns.ret;
        }
        FuncSym& fs = out_.funcs[static_cast<size_t>(c.idx)];
        if (!CheckRefArgs(e, fs, c.idx)) return tid::Error;
        e->ref = Ref::Function;
        e->index = c.idx;
        bool isCo = (fs.flags & kFnCoroutine) != 0;
        if (isCo && ctx == CallCtx::Plain) {
            Err(DiagCode::CoroutineCallContext, e->loc, "coroutine '" + e->name + "' must be started with 'spawn' or awaited with 'await'");
            return tid::Error;
        }
        if (!isCo && ctx == CallCtx::Spawn) {
            Err(DiagCode::SpawnTarget, e->loc, "'spawn' requires a coroutine; '" + e->name + "' is an ordinary function");
            return tid::Error;
        }
        if (!isCo && ctx == CallCtx::Await) {
            Err(DiagCode::SpawnTarget, e->loc, "'await' requires a coroutine call; '" + e->name + "' is an ordinary function");
            return tid::Error;
        }
        if (cur_) {
            CallEdge edge;
            edge.callee = c.idx;
            edge.loc = e->loc;
            if (isCo) { cur_->spawnees.push_back(edge); cur_->spawns = true; if (!cur_->firstSpawn.line) cur_->firstSpawn = e->loc; }
            else cur_->callees.push_back(edge);
        }
        return fs.ret;
    }

    // Deep-copies a simple assignment target (identifier / member / index with a literal or identifier index); null otherwise.
    ExprP CloneLvalue(const Expr& e) const {
        ExprP c = std::make_unique<Expr>();
        c->kind = e.kind;
        c->loc = e.loc;
        c->name = e.name;
        switch (e.kind) {
            case EK::Ident: return c;
            case EK::IntLit: c->ival = e.ival; c->litFlags = e.litFlags; return c;
            case EK::Member: c->a = CloneLvalue(*e.a); return c->a ? std::move(c) : nullptr;
            case EK::Index:
                c->a = CloneLvalue(*e.a);
                c->b = e.b ? CloneLvalue(*e.b) : nullptr;
                return (c->a && c->b) ? std::move(c) : nullptr;
            case EK::Binary:   // side-effect-free index arithmetic: `a[i + 1] %= 2.0`
                switch (e.op) {
                    case Tok::Plus: case Tok::Minus: case Tok::Star: case Tok::Slash: case Tok::Percent:
                    case Tok::Amp: case Tok::Pipe: case Tok::Caret: case Tok::Shl: case Tok::Shr: break;
                    default: return nullptr;
                }
                c->op = e.op;
                c->a = e.a ? CloneLvalue(*e.a) : nullptr;
                c->b = e.b ? CloneLvalue(*e.b) : nullptr;
                return (c->a && c->b) ? std::move(c) : nullptr;
            default: return nullptr;
        }
    }

    // Rewrites `e` (a unary/binary expression whose operands are already checked) into a call of the operator overload `fname`.
    TypeId SyntheticCall(ExprP& e, const std::string& fname) {
        if (!funcsByName_.count(fname)) {
            Err(DiagCode::InvalidOperands, e->loc, "no '" + fname + "' is defined for the operand type(s) '" + TN(e->a->type) + "'" + (e->b ? " and '" + TN(e->b->type) + "'" : std::string()),
                {"declare it, e.g.:  " + TN(e->a->type) + " " + fname + "(" + TN(e->a->type) + " a" + (e->b ? ", " + TN(e->b->type) + " b" : std::string()) + ") { ... }"});
            return tid::Error;
        }
        ExprP call = std::make_unique<Expr>();
        call->kind = EK::Call;
        call->loc = e->loc;
        call->name = fname;
        call->args.push_back(std::move(e->a));
        if (e->b) call->args.push_back(std::move(e->b));
        TypeId t = CheckCall(call, CallCtx::Plain, true);
        e = std::move(call);
        return t;
    }

    // Binary expression with a struct operand: user operator overload, `!=` through `==`, or fall through to the built-in
    // field-wise equality (returns false and leaves `e` untouched).
    bool TryStructOperator(ExprP& e, TypeId& result) {
        const Tok op = e->op;
        if (op == Tok::AndAnd || op == Tok::OrOr) return false;
        const std::string fname = std::string("operator") + TokName(op);
        if (funcsByName_.count(fname)) { result = SyntheticCall(e, fname); return true; }
        if (op == Tok::NotEq && funcsByName_.count("operator==")) {
            // a != b  ->  !(a == b)
            SourceLoc loc = e->loc;
            TypeId t = SyntheticCall(e, "operator==");
            if (t == tid::Error) { result = t; return true; }
            if (t != tid::Bool) { Err(DiagCode::InvalidOperands, loc, "'operator==' must return 'bool'"); result = tid::Error; return true; }
            e->type = t;
            ExprP n = std::make_unique<Expr>();
            n->kind = EK::Unary;
            n->loc = loc;
            n->op = Tok::Bang;
            n->a = std::move(e);
            n->type = tid::Bool;
            e = std::move(n);
            result = tid::Bool;
            return true;
        }
        if ((op == Tok::EqEq || op == Tok::NotEq) && e->a->type == e->b->type) return false;   // built-in field-wise equality
        result = SyntheticCall(e, fname);   // reports the missing operator
        return true;
    }

    TypeId CheckSpawn(ExprP& e) {
        if (!cur_ || inInit_) { Err(DiagCode::SpawnTarget, e->loc, "'spawn' cannot be used in a global initializer"); return tid::Error; }
        if (deferDepth_ > 0) { Err(DiagCode::InvalidDefer, e->loc, "cleanup blocks cannot spawn tasks"); return tid::Error; }
        if (e->a->kind != EK::Call) {
            Err(DiagCode::SpawnTarget, e->loc, "'spawn' requires a coroutine call, e.g. spawn Fn(args)");
            return tid::Error;
        }
        TypeId rt = CheckCall(e->a, CallCtx::Spawn);
        e->a->type = rt;
        if (rt == tid::Error) return tid::Error;
        return types_.TaskOf(rt);
    }

    bool RequiresPersistableLocals() const {
        return (cur_->flags & kFnCoroutine) && (!(cur_->flags & kFnAsync) || (cur_->flags & kFnSuspend));
    }

    // match (v) { pattern => expr, ... } as an expression: the statement checker validates patterns and exhaustiveness, then the
    // arm values are unified to one type the way the arms of `c ? a : b` are.
    TypeId CheckMatchExpr(ExprP& e) {
        if (!cur_ || inInit_) { Err(DiagCode::InvalidDeclaration, e->loc, "'match' expressions can only be used inside a function body"); return tid::Error; }
        Stmt& m = *e->match;
        if (m.cases.empty()) { Err(DiagCode::SyntaxError, e->loc, "a match expression needs at least one arm"); return tid::Error; }
        CheckMatch(e->match);
        std::vector<ExprP*> arms;
        bool bad = false;
        for (SwitchCase& c : m.cases) {
            ExprP& v = c.body[0]->expr;
            arms.push_back(&v);
            if (v->type == tid::Error) bad = true;
        }
        if (bad || m.type == tid::Error) return tid::Error;
        for (ExprP* a : arms)
            if ((*a)->type == tid::Void) { Err(DiagCode::TypeMismatch, (*a)->loc, "this match arm has no value"); return tid::Error; }
        for (int pass = 0; pass < 2; ++pass)
            for (size_t i = 1; i < arms.size(); ++i)
                if (Unify(*arms[0], *arms[i], (*arms[i])->loc) == tid::Error) return tid::Error;
        for (ExprP* a : arms)
            if ((*a)->isPoly && !Finalize(*a)) return tid::Error;
        const TypeId t = (*arms[0])->type;
        for (ExprP* a : arms)
            if ((*a)->type != t) {
                Err(DiagCode::TypeMismatch, (*a)->loc, "match arms have different types: '" + TN(t) + "' and '" + TN((*a)->type) + "'; insert an explicit conversion");
                return tid::Error;
            }
        return t;
    }

    // value?  on an Option<T> / Result<T, E>: yields the payload, or returns None / Error(e) from the current function.
    TypeId CheckTry(ExprP& e) {
        if (!cur_ || inInit_) { Err(DiagCode::InvalidDeclaration, e->loc, "'?' can only be used inside a function body"); return tid::Error; }
        if (deferDepth_ > 0) { Err(DiagCode::InvalidDefer, e->loc, "'?' returns from the function, which a cleanup block cannot do"); return tid::Error; }
        Check(e->a);
        const TypeId t = e->a->type;
        if (t == tid::Error) return tid::Error;
        const VariantInfo* vi = VariantOf(t);
        if (!vi) {
            Err(DiagCode::TypeMismatch, e->loc, "'?' needs an Option or Result operand, but this is '" + TN(t) + "'");
            return tid::Error;
        }
        const VariantInfo* rvi = VariantOf(cur_->ret);
        if (!rvi || rvi->kind != vi->kind) {
            Err(DiagCode::TypeMismatch, e->loc, std::string("'?' on ") + (vi->kind == 1 ? "an Option" : "a Result") + " needs the function to return " +
                (vi->kind == 1 ? "an Option" : "a Result") + ", but it returns '" + TN(cur_->ret) + "'");
            return tid::Error;
        }
        if (vi->kind == 2 && rvi->e != vi->e) {
            Err(DiagCode::TypeMismatch, e->loc, "'?' cannot convert the error type '" + TN(vi->e) + "' to '" + TN(rvi->e) + "'; the error types must be identical");
            return tid::Error;
        }
        e->index = static_cast<int32_t>(vi->valueSlot);
        return vi->t;
    }

    // sync { A(); B(); }    -> tuple of the children's values (void children contribute nothing)
    // race { A(); B(); }    -> RaceResult<TA, TB>: the first finished child wins, the others are cancelled
    // rush { A(); B(); }    -> RaceResult<TA, TB>: the first finished child wins, the others keep running
    // branch { A(); B(); }  -> void statement: starts the children and continues (they end with the enclosing coroutine)
    TypeId CheckGroup(ExprP& e) {
        const bool isBranch = e->name == "branch";
        const bool isRace = e->name == "race" || e->name == "rush";   // the "first finished child" forms
        const std::string what = e->name;
        if (!cur_ || inInit_ || !(cur_->flags & kFnCoroutine)) {
            Err(DiagCode::AwaitOutsideCoroutine, e->loc, "'" + what + "' can only be used inside a coroutine");
            return tid::Error;
        }
        if (deferDepth_ > 0) { Err(DiagCode::InvalidDefer, e->loc, isBranch ? "cleanup blocks cannot start tasks" : "cleanup blocks cannot suspend"); return tid::Error; }
        if (!isBranch && e.get() != allowedAwait_) {
            Err(DiagCode::AwaitPosition, e->loc, "'" + what + "' must be the whole expression of a statement",
                {"write 'T value = " + what + " { ... };', 'value = " + what + " { ... };', '" + what + " { ... }' or 'return " + what + " { ... };'"});
            return tid::Error;
        }
        const size_t n = e->args.size();
        if (n < (isRace ? 2u : 1u) || n > 8) {
            Err(DiagCode::ArgumentCount, e->loc, "'" + what + "' needs " + (isRace ? "between 2 and 8" : "between 1 and 8") + " coroutine calls");
            return tid::Error;
        }
        if (isBranch) {   // starts tasks but never suspends: no handles, no hidden locals, no persistence requirements
            bool ok = true;
            for (auto& c : e->args) {
                if (c->kind != EK::Call) { Err(DiagCode::SpawnTarget, c->loc, "each entry of 'branch' must be a coroutine call, e.g. Load();"); ok = false; continue; }
                ExprP sp = std::make_unique<Expr>();
                sp->kind = EK::Spawn; sp->loc = c->loc;
                sp->a = std::move(c);
                TypeId tt = CheckSpawn(sp);
                c = std::move(sp);
                if (tt == tid::Error) { ok = false; continue; }
                c->type = tt;
            }
            return ok ? tid::Void : tid::Error;
        }
        CheckLiveLocalsPersistable(e->loc);
        std::vector<TypeId> ch;
        std::vector<TypeId> handleTypes;
        bool ok = true;
        for (auto& c : e->args) {
            if (c->kind != EK::Call) { Err(DiagCode::SpawnTarget, c->loc, "each entry of '" + what + "' must be a coroutine call, e.g. Load();"); ok = false; continue; }
            ExprP sp = std::make_unique<Expr>();
            sp->kind = EK::Spawn; sp->loc = c->loc;
            sp->a = std::move(c);
            TypeId tt = CheckSpawn(sp);
            c = std::move(sp);
            if (tt == tid::Error) { ok = false; continue; }
            c->type = tt;
            const TypeId childT = types_.Get(tt).elem;
            if (K(childT) == TypeKind::DynArray) {   // the group's result is a tuple / RaceResult, and arrays cannot be tuple elements
                Err(DiagCode::InvalidDeclaration, c->loc, "a " + what + " branch cannot produce '" + TN(childT) + "'",
                    {"spawn the coroutine into a 'Task<" + TN(childT) + ">' and await it instead"});
                ok = false;
                continue;
            }
            handleTypes.push_back(tt);
            ch.push_back(childT);
        }
        if (!ok) return tid::Error;
        e->str = pendingCheckpoint_;   // a checkpoint label names the first suspension of the group
        if (!pendingCheckpoint_.empty()) pendingCheckpoint_.clear();
        const std::string base = "$g" + std::to_string(groupCount_++);
        for (size_t i = 0; i < n; ++i) e->locals.push_back(DeclareLocal(base + "." + std::to_string(i), handleTypes[i], false, e->loc));
        if (isRace) e->locals.push_back(DeclareLocal(base + ".w", tid::I32, false, e->loc));
        for (size_t i = 0; i < n; ++i) if (ch[i] != tid::Void) e->locals.push_back(DeclareLocal(base + ".v" + std::to_string(i), ch[i], false, e->loc));
        if (isRace) return RaceOf(ch);
        std::vector<TypeId> vals;
        for (TypeId t : ch) if (t != tid::Void) vals.push_back(t);
        if (vals.empty()) return tid::Void;
        if (vals.size() == 1) return vals[0];
        return TupleOf(vals);
    }

    // Every local in scope at a suspension point is saved with the coroutine, so each must be persistable. The hidden local that
    // holds the sequence of `for (T x : temporary)` is reported in terms of the loop rather than by its internal name.
    void CheckLiveLocalsPersistable(const SourceLoc& at) {
        if (!RequiresPersistableLocals()) return;
        for (const auto& sc : scopes_) {
            for (const auto& kv : sc) {
                const LocalSym& ls = cur_->locals[static_cast<size_t>(kv.second)];
                if (types_.IsPersistable(ls.type)) continue;
                if (ls.name.compare(0, 5, "$seq.") == 0)
                    Err(DiagCode::NonPersistableLive, at,
                        "the sequence of the 'for' loop over '" + ls.name.substr(5) + "' is a temporary '" + TN(ls.type) + "' that is live across this suspension point but cannot be saved",
                        {"loop over the array variable itself (for (T x : array)) or finish the loop before awaiting"});
                else
                    Err(DiagCode::NonPersistableLive, at,
                        "local '" + ls.name + "' of type '" + TN(ls.type) + "' is live across this suspension point but cannot be saved",
                        {"declare the coroutine 'async' without 'suspend', narrow the variable's scope, or register a persistence adapter"});
            }
        }
    }

    TypeId CheckAwait(ExprP& e) {
        if (!cur_ || inInit_ || !(cur_->flags & kFnCoroutine)) {
            Err(DiagCode::AwaitOutsideCoroutine, e->loc, "'await' can only be used inside a coroutine");
            return tid::Error;
        }
        if (deferDepth_ > 0) { Err(DiagCode::InvalidDefer, e->loc, "cleanup blocks cannot suspend"); return tid::Error; }
        if (e.get() != allowedAwait_) {
            Err(DiagCode::AwaitPosition, e->loc, "'await' must be the whole expression of a statement",
                {"write 'T value = await ...;', 'value = await ...;', 'await ...;' or 'return await ...;'"});
            return tid::Error;
        }
        CheckLiveLocalsPersistable(e->loc);
        ExprP& op = e->a;
        TypeId result = tid::Error;
        if (op->kind == EK::Call) {
            TypeId rt = CheckCall(op, CallCtx::Await);
            op->type = rt;
            if (rt == tid::Error) return tid::Error;
            if (op->ref == Ref::Builtin) { e->awaitKind = op->builtin; result = tid::Void; }
            else if (op->ref == Ref::Native) { e->awaitKind = 5; result = rt; }   // an async native operation
            else { e->awaitKind = 4; result = rt; }
        } else {
            Check(op);
            TypeId t = op->type;
            if (t == tid::Error) return tid::Error;
            if (K(t) != TypeKind::Task) {
                Err(DiagCode::TypeMismatch, op->loc, "'await' requires a coroutine call, WaitSeconds/WaitFrames, or a Task value but found '" + TN(t) + "'");
                return tid::Error;
            }
            e->awaitKind = 3;
            result = types_.Get(t).elem;
        }
        e->name = pendingCheckpoint_;
        if (!pendingCheckpoint_.empty()) pendingCheckpoint_.clear();
        return result;
    }

    // ===== statements, effects, entry point follow (appended) =====

    // ---- control-flow queries ---------------------------------------------------------------------------
    // ---- definite assignment (DesignAdditions AU) ------------------------------------------------------------------------
    // A post-pass over a checked function body. `un` holds the locals declared as `T x;` that are not assigned on every path reaching
    // the current point; `dead` marks unreachable code (the state is then "everything assigned", the identity of a join).
    struct DaState { std::set<int32_t> un; bool dead = false; };
    struct DaCtx { std::vector<DaState> breaks, conts; bool isLoop = false; };
    DaState da_;
    std::vector<DaCtx> daCtx_;
    int daTracked_ = 0;

    static DaState DaJoin(const DaState& a, const DaState& b) {
        if (a.dead) return b;
        if (b.dead) return a;
        DaState r = a;
        r.un.insert(b.un.begin(), b.un.end());
        return r;
    }
    static DaState DaDead() { DaState d; d.dead = true; return d; }

    void DaUse(const Expr& e) {
        if (da_.dead || !da_.un.count(e.index)) return;
        Err(DiagCode::UseBeforeAssign, e.loc, "variable '" + e.name + "' may be used before it is assigned",
            {"assign it on every path before reading it, or give it an initializer; a struct must be assigned as a whole before its fields are used"});
        da_.un.erase(e.index);   // one diagnostic per variable
    }

    void DaExpr(Expr* e) {
        if (!e) return;
        switch (e->kind) {
            case EK::Ident:
                if (e->ref == Ref::Local) DaUse(*e);
                return;
            case EK::Assign:
                if (e->op == Tok::Assign && e->a && e->a->kind == EK::Ident && e->a->ref == Ref::Local) {
                    DaExpr(e->b.get());
                    if (!da_.dead) da_.un.erase(e->a->index);
                    return;
                }
                DaExpr(e->a.get());
                DaExpr(e->b.get());
                return;
            case EK::Binary:
                if (e->op == Tok::AndAnd || e->op == Tok::OrOr) {
                    DaExpr(e->a.get());
                    const DaState after = da_;
                    DaExpr(e->b.get());
                    da_ = after;   // the right operand may not run: its assignments do not count
                    return;
                }
                break;
            case EK::Ternary: {
                DaExpr(e->a.get());
                const DaState start = da_;
                DaExpr(e->b.get());
                const DaState one = da_;
                da_ = start;
                DaExpr(e->c.get());
                da_ = DaJoin(one, da_);
                return;
            }
            default: break;
        }
        DaExpr(e->a.get());
        DaExpr(e->b.get());
        DaExpr(e->c.get());
        for (auto& x : e->args) DaExpr(x.get());
        if (e->match) DaStmt(e->match.get());
    }

    void DaBlock(std::vector<StmtP>& v) { for (auto& st : v) DaStmt(st.get()); }

    // Runs the body of a loop-like construct; returns the state on leaving through `break`s.
    DaState DaLoopExit(const DaState& condFalse, const DaCtx& ctx) {
        DaState r = condFalse;
        for (const auto& b : ctx.breaks) r = DaJoin(r, b);
        return r;
    }

    void DaStmt(Stmt* s) {
        if (!s) return;
        switch (s->kind) {
            case SK::Empty: case SK::Checkpoint: case SK::ForEach: return;
            case SK::Block: DaBlock(s->body); return;
            case SK::ExprStmt: case SK::Yield: DaExpr(s->expr.get()); return;
            case SK::Unpack: DaExpr(s->expr.get()); return;
            case SK::VarDecl:
                DaExpr(s->expr.get());
                if (s->unassigned && s->local >= 0 && !da_.dead) da_.un.insert(s->local);
                return;
            case SK::If: {
                DaExpr(s->expr.get());
                const DaState start = da_;
                DaStmt(s->thenS.get());
                const DaState one = da_;
                da_ = start;
                DaStmt(s->elseS.get());
                da_ = DaJoin(one, da_);
                return;
            }
            case SK::While: {
                DaExpr(s->expr.get());
                const DaState entry = da_;
                daCtx_.push_back(DaCtx{{}, {}, true});
                DaStmt(s->thenS.get());
                DaCtx ctx = std::move(daCtx_.back());
                daCtx_.pop_back();
                da_ = DaLoopExit(IsTrueLiteral(s->expr.get()) ? DaDead() : entry, ctx);
                return;
            }
            case SK::DoWhile: {
                daCtx_.push_back(DaCtx{{}, {}, true});
                DaStmt(s->thenS.get());
                DaCtx ctx = std::move(daCtx_.back());
                daCtx_.pop_back();
                for (const auto& c : ctx.conts) da_ = DaJoin(da_, c);
                DaExpr(s->expr.get());
                da_ = DaLoopExit(IsTrueLiteral(s->expr.get()) ? DaDead() : da_, ctx);
                return;
            }
            case SK::For: {
                DaStmt(s->init.get());
                DaExpr(s->expr.get());
                const DaState entry = da_;
                daCtx_.push_back(DaCtx{{}, {}, true});
                DaStmt(s->thenS.get());
                DaCtx ctx = std::move(daCtx_.back());
                daCtx_.pop_back();
                for (const auto& c : ctx.conts) da_ = DaJoin(da_, c);
                DaExpr(s->stepExpr.get());
                DaStmt(s->step.get());
                da_ = DaLoopExit((!s->expr || IsTrueLiteral(s->expr.get())) ? DaDead() : entry, ctx);
                return;
            }
            case SK::Switch: case SK::Match: {
                DaExpr(s->expr.get());
                const DaState start = da_;
                bool hasDefault = false;
                for (const auto& c : s->cases) hasDefault = hasDefault || c.isDefault;
                daCtx_.push_back(DaCtx{{}, {}, false});
                // `switch` sections fall through into the next one (a warning, but legal); `match` arms never do
                DaState out = DaDead();
                DaState prev = DaDead();
                for (auto& c : s->cases) {
                    da_ = s->kind == SK::Switch ? DaJoin(start, prev) : start;
                    DaBlock(c.body);
                    prev = da_;
                    if (s->kind == SK::Match) out = DaJoin(out, da_);
                }
                if (s->kind == SK::Switch) out = prev;   // only the last section leaves the switch by running off its end
                DaCtx ctx = std::move(daCtx_.back());
                daCtx_.pop_back();
                // a `match` is exhaustive by construction; a `switch` without `default` may run no section at all
                if (s->kind == SK::Switch && !hasDefault) out = DaJoin(out, start);
                da_ = DaLoopExit(out, ctx);
                return;
            }
            case SK::Break:
                if (!daCtx_.empty()) daCtx_.back().breaks.push_back(da_);
                da_ = DaDead();
                return;
            case SK::Continue:
                for (size_t i = daCtx_.size(); i-- > 0;)
                    if (daCtx_[i].isLoop) { daCtx_[i].conts.push_back(da_); break; }
                da_ = DaDead();
                return;
            case SK::Return:
                DaExpr(s->expr.get());
                da_ = DaDead();
                return;
            case SK::Defer: {
                // a cleanup block can run at any exit after this point: it may only use what is assigned right here
                const DaState saved = da_;
                DaStmt(s->thenS.get());
                da_ = saved;
                return;
            }
        }
    }

    void CheckDefiniteAssignment(Stmt& body) {
        da_ = DaState();
        daCtx_.clear();
        DaStmt(&body);
    }

    static bool IsTrueLiteral(const Expr* e) { return e && e->kind == EK::BoolLit && e->bval; }

    static bool HasBreak(const Stmt& s) {
        switch (s.kind) {
            case SK::Break: return true;
            case SK::Block: for (const auto& c : s.body) if (HasBreak(*c)) return true; return false;
            case SK::If: return (s.thenS && HasBreak(*s.thenS)) || (s.elseS && HasBreak(*s.elseS));
            default: return false;   // nested loops / switches bind their own breaks
        }
    }

    static bool EndsWithJump(const Stmt& s) {
        switch (s.kind) {
            case SK::Break: case SK::Continue: case SK::Return: return true;
            case SK::Block: return !s.body.empty() && EndsWithJump(*s.body.back());
            default: return false;
        }
    }

    static bool AlwaysReturns(const Stmt& s) {
        switch (s.kind) {
            case SK::Return: return true;
            case SK::Block: for (const auto& c : s.body) if (AlwaysReturns(*c)) return true; return false;
            case SK::If: return s.elseS && AlwaysReturns(*s.thenS) && AlwaysReturns(*s.elseS);
            case SK::While: return IsTrueLiteral(s.expr.get()) && !HasBreak(*s.thenS);
            case SK::For: return (!s.expr || IsTrueLiteral(s.expr.get())) && !HasBreak(*s.thenS);
            case SK::DoWhile: return AlwaysReturns(*s.thenS) || (IsTrueLiteral(s.expr.get()) && !HasBreak(*s.thenS));
            case SK::Match: {
                // exhaustive by construction (checked in CheckMatch); every arm must return and none may leave through `break`
                if (s.cases.empty()) return false;
                for (const auto& c : s.cases) {
                    bool r = false;
                    for (const auto& b : c.body) { if (HasBreak(*b)) return false; if (AlwaysReturns(*b)) r = true; }
                    if (!r) return false;
                }
                return true;
            }
            case SK::Switch: {
                bool hasDefault = false;
                for (const auto& c : s.cases) {
                    if (c.isDefault) hasDefault = true;
                    for (const auto& b : c.body) if (HasBreak(*b)) return false;
                    if (!c.body.empty()) {
                        bool r = false;
                        for (const auto& b : c.body) if (AlwaysReturns(*b)) { r = true; break; }
                        if (!r) return false;
                    }
                }
                return hasDefault;
            }
            default: return false;
        }
    }

    // ---- statements --------------------------------------------------------------------------------------
    void CheckScoped(StmtP& s) {
        if (!s) return;
        PushScope();
        CheckStmt(s);
        PopScope();
    }

    void FlushPendingCheckpoint() {
        if (!pendingCheckpoint_.empty()) {
            Err(DiagCode::DuplicateCheckpoint, pendingCheckpointLoc_,
                "checkpoint '" + pendingCheckpoint_ + "' must be immediately followed by a statement containing 'await'");
            pendingCheckpoint_.clear();
        }
    }

    const Expr* AwaitCandidate(const ExprP& e) const {
        if (!e) return nullptr;
        auto suspends = [](const ExprP& x) { return x->kind == EK::Await || (x->kind == EK::Group && x->name != "branch"); };
        if (suspends(e)) return e.get();
        if (e->kind == EK::Assign && e->op == Tok::Assign && e->b && suspends(e->b)) return e->b.get();
        return nullptr;
    }

    // ---- `for (T x : seq)` and `for (I i, T x : seq)` (DesignAdditions AB) ------------------------------------------
    // Lowered here, after the sequence's type is known, into constructs the rest of the pipeline already handles:
    //
    //     for (uint32 $idx.x = 0; $idx.x < <len>; ++$idx.x) { const T x = <seq>[$idx.x]; [const I i = I($idx.x);] body }
    //
    // so code generation, optimizer, verifier, snapshots and the disassembler need no new cases. A sequence that is a plain
    // variable path (`a`, `cfg.pts`, `grid[2]`) is re-read by every use, so the loop sees the live array and a body that
    // adds or removes elements can never index out of bounds. Any other sequence expression (a call result, `a.Slice(..)`, `m[i]`)
    // is evaluated exactly once into a hidden local that owns it for the duration of the loop.
    static bool IsStablePath(const Expr& e) {
        switch (e.kind) {
            case EK::Ident: return true;
            case EK::Member: return e.a && IsStablePath(*e.a);
            case EK::Index: return e.a && e.b && e.b->kind == EK::IntLit && IsStablePath(*e.a);
            default: return false;
        }
    }
    static ExprP ClonePath(const Expr& e) {
        ExprP c = std::make_unique<Expr>();
        c->kind = e.kind; c->loc = e.loc; c->name = e.name; c->ival = e.ival; c->litFlags = e.litFlags;
        if (e.a) c->a = ClonePath(*e.a);
        if (e.b) c->b = ClonePath(*e.b);
        return c;
    }
    static ExprP NewExpr(EK kind, const SourceLoc& loc) { ExprP e = std::make_unique<Expr>(); e->kind = kind; e->loc = loc; return e; }
    static ExprP NewIdent(const std::string& name, const SourceLoc& loc) { ExprP e = NewExpr(EK::Ident, loc); e->name = name; return e; }
    static StmtP NewStmt(SK kind, const SourceLoc& loc) { StmtP s = std::make_unique<Stmt>(); s->kind = kind; s->loc = loc; return s; }

    // `for (T i : lo..hi) body` (DesignAdditions AJ): i runs over lo, lo+1, ... hi-1 (nothing when lo >= hi). Lowered to
    //   { T $lo = lo; T $hi = hi; for (T $idx = $lo; $idx < $hi; $idx++) { const T i = $idx; body } }
    // so both bounds are evaluated once (lo first), convert like an assignment to T, the counter never overflows (the loop
    // ends before the increment can pass hi) and the loop is the fused counted loop the code generator already knows.
    void CheckRangeFor(StmtP& stmt) {
        Stmt& s = *stmt;
        const SourceLoc loc = s.loc;
        const std::string tag = s.name;
        const std::string loName = "$lo." + tag, hiName = "$hi." + tag, ctrName = "$idx." + tag;
        PushScope();
        TypeId elemT = tid::Error;
        bool ok = true;
        bool autoRange = false;   // `auto` loop variable: the bounds were checked up front
        if (s.hasIndex) {
            Err(DiagCode::InvalidDeclaration, s.idxLoc, "an integer range loop declares only the loop variable: write 'for (int32 i : 0..n)'");
            ok = false;
        }
        if (!s.declType.dims.empty() || s.declType.isDynArray || s.declType.isRef) {
            Err(DiagCode::InvalidDeclaration, s.nameLoc, "the variable of an integer range loop must be a plain integer");
            ok = false;
        } else if (IsAutoSyntax(s.declType) && s.declType.args.empty()) {
            // `for (auto i : lo..hi)`: the type of whichever bound is typed; two untyped literals give int32 (int64 when one does not fit).
            autoRange = true;
            auto checkBound = [&](ExprP& b) {
                allowedAwait_ = AwaitCandidate(b) == b.get() ? b.get() : nullptr;
                Check(b);
                allowedAwait_ = nullptr;
            };
            checkBound(s.expr);
            checkBound(s.rangeHi);
            if (s.expr->type != tid::Error && s.rangeHi->type != tid::Error) {
                const bool loPoly = s.expr->isPoly && s.expr->type == tid::IntLit;
                const bool hiPoly = s.rangeHi->isPoly && s.rangeHi->type == tid::IntLit;
                if (!loPoly) elemT = s.expr->type;
                else if (!hiPoly) elemT = s.rangeHi->type;
                else elemT = (Fits(tid::I32, s.expr->constValue) && Fits(tid::I32, s.rangeHi->constValue)) ? tid::I32 : tid::I64;
                if (elemT != tid::Error && !types_.IsInteger(elemT)) {
                    Err(DiagCode::InvalidDeclaration, s.nameLoc, "the variable of an integer range loop must be an integer type, not '" + TN(elemT) + "'");
                    elemT = tid::Error;
                }
            }
            if (elemT == tid::Error) ok = false;
            else s.declType.name = TN(elemT);   // from here on it is an ordinary typed loop; both bounds are already checked
        } else {
            elemT = ResolveType(s.declType, false);
            if (elemT != tid::Error && !types_.IsInteger(elemT)) {
                Err(DiagCode::InvalidDeclaration, s.nameLoc, "the variable of an integer range loop must be an integer type, not '" + TN(elemT) + "'");
                elemT = tid::Error;
            }
            if (elemT == tid::Error) ok = false;
        }
        if (!ok) {   // still check the bounds and the body, with an error-typed variable, so no follow-up errors appear
            if (!autoRange) { Check(s.expr); Check(s.rangeHi); }
            ++loopDepth_; ++breakDepth_;
            PushScope();
            DeclareLocal(s.name, tid::Error, true, s.nameLoc);
            CheckStmt(s.thenS);
            PopScope();
            --loopDepth_; --breakDepth_;
            PopScope();
            stmt = NewStmt(SK::Empty, loc);
            return;
        }
        TypeSyntax plain = s.declType;
        plain.isConst = false;
        auto hidden = [&](const std::string& name, ExprP init, bool checked = false) {
            StmtP d = NewStmt(SK::VarDecl, loc);
            d->name = name;
            d->declType = plain;
            d->expr = std::move(init);
            d->exprChecked = checked && autoRange;
            CheckStmt(d);
            return d;
        };
        StmtP loDecl = hidden(loName, std::move(s.expr), true);
        StmtP hiDecl = hidden(hiName, std::move(s.rangeHi), true);
        StmtP init = hidden(ctrName, NewIdent(loName, loc));

        ExprP cond = NewExpr(EK::Binary, loc);
        cond->op = Tok::Less;
        cond->a = NewIdent(ctrName, loc);
        cond->b = NewIdent(hiName, loc);
        RequireBool(cond, "condition");

        ExprP step = NewExpr(EK::Unary, loc);
        step->op = Tok::PlusPlus;
        step->a = NewIdent(ctrName, loc);
        Check(step);
        Finalize(step);

        StmtP elem = NewStmt(SK::VarDecl, s.nameLoc);
        elem->name = s.name;
        elem->declType = std::move(s.declType);
        elem->isConst = true;
        elem->expr = NewIdent(ctrName, s.nameLoc);

        ++loopDepth_; ++breakDepth_;
        PushScope();
        CheckStmt(elem);
        if (elem->local >= 0) { cur_->locals[static_cast<size_t>(elem->local)].loopVar = true; cur_->locals[static_cast<size_t>(elem->local)].rangeVar = true; }
        StmtP user = std::move(s.thenS);
        CheckStmt(user);
        PopScope();
        --loopDepth_; --breakDepth_;
        PopScope();

        StmtP body = NewStmt(SK::Block, loc);
        body->body.push_back(std::move(elem));
        body->body.push_back(std::move(user));
        StmtP loop = NewStmt(SK::For, loc);
        loop->pragma = s.pragma;
        loop->init = std::move(init);
        loop->expr = std::move(cond);
        loop->stepExpr = std::move(step);
        loop->thenS = std::move(body);
        StmtP wrap = NewStmt(SK::Block, loc);
        wrap->body.push_back(std::move(loDecl));
        wrap->body.push_back(std::move(hiDecl));
        wrap->body.push_back(std::move(loop));
        stmt = std::move(wrap);
    }

    void CheckForEach(StmtP& stmt) {
        Stmt& s = *stmt;
        if (!s.expr || !s.thenS) return;   // a syntax error was already reported
        if (s.rangeHi) { CheckRangeFor(stmt); return; }
        const SourceLoc loc = s.loc;
        const std::string tag = s.name;    // hidden locals are named after the element variable: stable under unrelated edits
        const std::string ctrName = "$idx." + tag;
        const std::string seqName = "$seq." + tag;
        const SourceLoc seqLoc = s.expr->loc;
        PushScope();   // owns the hidden locals, like the init scope of a classic `for`

        // 1. type of the sequence (a variable path is probed on a clone so the original stays unchecked for re-use)
        const bool stable = IsStablePath(*s.expr);
        TypeId st;
        if (stable) { ExprP probe = ClonePath(*s.expr); st = Check(probe); }
        else { st = Check(s.expr); }
        TypeId elemT = tid::Error;
        uint32_t fixedCount = 0;
        bool fixedArray = false;
        bool isMap = false;   // for (K key, V value : map): the entries in key order, DesignAdditions AR
        if (st != tid::Error) {
            const TypeDesc& d = types_.Get(st);
            if (d.kind == TypeKind::DynArray) {
                elemT = d.elem;
                isMap = types_.IsMap(st);
                if (isMap && !s.hasIndex) {
                    Err(DiagCode::TypeMismatch, seqLoc, "a map loop needs a key and a value variable: for (" + TN(types_.MapKey(st)) + " key, " + TN(types_.MapValue(st)) + " value : map)");
                    elemT = tid::Error;
                }
            }
            else if (d.kind == TypeKind::Array) { elemT = d.elem; fixedCount = d.count; fixedArray = true; }
            else if (auto sp = spans_.find(st); sp != spans_.end()) elemT = sp->second.elem;
            else if (st == tid::String) elemT = tid::U8;   // the bytes of the string (strings are byte sequences)
            else Err(DiagCode::TypeMismatch, seqLoc, "cannot iterate over '" + TN(st) + "'; the sequence of a 'for (T x : seq)' loop must be an array, a Span or a string");
        }

        // 2. the index variable's type
        TypeId idxT = tid::U32;
        if (s.hasIndex && !isMap) {
            if (!s.idxType.dims.empty() || s.idxType.isDynArray || s.idxType.isRef) {
                Err(DiagCode::InvalidDeclaration, s.idxLoc, "the index variable of a 'for' loop must be a plain integer");
                idxT = tid::Error;
            } else if (IsAutoSyntax(s.idxType) && s.idxType.args.empty()) {
                idxT = tid::U32;   // `for (auto i, T x : seq)`: the counter's own type
            } else {
                idxT = ResolveType(s.idxType, false);
                if (idxT != tid::Error && idxT != tid::I32 && idxT != tid::U32 && idxT != tid::I64 && idxT != tid::U64) {
                    Err(DiagCode::InvalidDeclaration, s.idxLoc, "the index variable of a 'for' loop must be int32, uint32, int64 or uint64, not '" + TN(idxT) + "'");
                    idxT = tid::Error;
                }
            }
        }

        // The sequence or a declaration is invalid: still check the body (with error-typed variables, so no follow-up errors).
        auto bail = [&]() {
            ++loopDepth_; ++breakDepth_;
            PushScope();
            if (!IsAutoSyntax(s.declType)) ResolveType(s.declType, false);
            DeclareLocal(s.name, tid::Error, true, s.nameLoc);
            if (s.hasIndex) DeclareLocal(s.idxName, tid::Error, true, s.idxLoc);
            CheckStmt(s.thenS);
            PopScope();
            --loopDepth_; --breakDepth_;
            PopScope();
            stmt = NewStmt(SK::Empty, loc);
        };
        if (elemT == tid::Error || idxT == tid::Error) { bail(); return; }

        // 3. hidden local for a sequence that is not a plain variable
        StmtP hoist;
        if (!stable) {
            hoist = NewStmt(SK::VarDecl, loc);
            hoist->name = seqName;
            hoist->type = st;
            hoist->expr = std::move(s.expr);
            hoist->local = DeclareLocal(seqName, st, false, loc);
        }
        auto seqRef = [&]() { return stable ? ClonePath(*s.expr) : NewIdent(seqName, seqLoc); };

        // 4. the counter, loop condition and step
        StmtP init = NewStmt(SK::VarDecl, loc);
        init->name = ctrName;
        init->declType.name = "uint32"; init->declType.loc = loc; init->declType.valid = true;
        init->expr = NewExpr(EK::IntLit, loc);
        CheckStmt(init);

        ExprP cond = NewExpr(EK::Binary, loc);
        cond->op = Tok::Less;
        cond->a = NewIdent(ctrName, loc);
        if (fixedArray) { cond->b = NewExpr(EK::IntLit, loc); cond->b->ival = fixedCount; }
        else { cond->b = NewExpr(EK::Member, loc); cond->b->name = "Length"; cond->b->a = seqRef(); }
        RequireBool(cond, "condition");

        ExprP step = NewExpr(EK::Unary, loc);
        step->op = Tok::PlusPlus;
        step->a = NewIdent(ctrName, loc);
        Check(step);
        Finalize(step);

        // 5. body: `const T x = seq[counter];` then the optional index variable, then the user's statement
        StmtP body = NewStmt(SK::Block, loc);
        StmtP elem = NewStmt(SK::VarDecl, s.nameLoc);
        elem->name = s.name;
        elem->declType = std::move(s.declType);
        elem->isConst = true;
        elem->expr = NewExpr(EK::Index, s.nameLoc);
        elem->expr->a = seqRef();
        elem->expr->b = NewIdent(ctrName, s.nameLoc);
        auto entryField = [&](const char* field, const SourceLoc& at) {   // seq[counter].field over the raw entry array of a map
            ExprP raw = NewExpr(EK::Index, at);
            raw->builtin = 50;
            raw->a = seqRef();
            raw->b = NewIdent(ctrName, at);
            ExprP m = NewExpr(EK::Member, at);
            m->name = field;
            m->a = std::move(raw);
            return m;
        };
        if (isMap) elem->expr = entryField("value", s.nameLoc);
        StmtP idx;
        if (s.hasIndex) {
            idx = NewStmt(SK::VarDecl, s.idxLoc);
            idx->name = s.idxName;
            idx->declType = s.idxType;
            idx->isConst = true;
            if (isMap) idx->expr = entryField("key", s.idxLoc);
            else if (idxT == tid::I32) {   // the counter is uint32; the conversion is checked (a length never exceeds int32 in practice)
                idx->expr = NewExpr(EK::Cast, s.idxLoc);
                idx->expr->castType = s.idxType;
                idx->expr->castType.isConst = false;
                idx->expr->a = NewIdent(ctrName, s.idxLoc);
            } else idx->expr = NewIdent(ctrName, s.idxLoc);
        }

        ++loopDepth_; ++breakDepth_;
        PushScope();
        CheckStmt(elem);   // before the index variable exists, so `for (uint32 a, int32 x : a)` still resolves the sequence `a`
        if (elem->local >= 0) cur_->locals[static_cast<size_t>(elem->local)].loopVar = true;
        if (idx) {
            CheckStmt(idx);
            if (idx->local >= 0) cur_->locals[static_cast<size_t>(idx->local)].loopVar = true;
        }
        StmtP user = std::move(s.thenS);
        CheckStmt(user);
        PopScope();
        --loopDepth_; --breakDepth_;
        PopScope();

        // 6. rewrite the node: [hoisted sequence] + a plain For
        body->body.push_back(std::move(elem));
        if (idx) body->body.push_back(std::move(idx));
        body->body.push_back(std::move(user));
        StmtP loop = NewStmt(SK::For, loc);
        loop->pragma = s.pragma;
        loop->init = std::move(init);
        loop->expr = std::move(cond);
        loop->stepExpr = std::move(step);
        loop->thenS = std::move(body);
        if (hoist) {
            StmtP wrap = NewStmt(SK::Block, loc);
            wrap->body.push_back(std::move(hoist));
            wrap->body.push_back(std::move(loop));
            stmt = std::move(wrap);
        } else stmt = std::move(loop);
    }

    void CheckStmt(StmtP& s) {
        switch (s->kind) {
            case SK::Empty: return;
            case SK::ForEach: CheckForEach(s); return;
            case SK::Block: {
                PushScope();
                for (auto& c : s->body) {
                    CheckStmt(c);
                    if (c->kind != SK::Checkpoint) FlushPendingCheckpoint();
                }
                FlushPendingCheckpoint();
                PopScope();
                return;
            }
            case SK::ExprStmt: {
                allowedAwait_ = AwaitCandidate(s->expr);
                Check(s->expr);
                allowedAwait_ = nullptr;
                Finalize(s->expr);
                return;
            }
            case SK::VarDecl: {
                // `auto x = expr;` (DesignAdditions AT): the type is the finalized type of the initializer. `auto` is not a keyword: a
                // user type of that name keeps its meaning.
                const bool isAuto = IsAutoSyntax(s->declType);
                TypeId t = tid::Error;
                if (isAuto) {
                    t = InferAutoLocal(*s);
                    if (s->declType.isConst) s->isConst = true;
                    s->type = t;
                    s->local = DeclareLocal(s->name, t, s->isConst, s->loc);
                    return;
                }
                t = ResolveType(s->declType, false);
                if (s->declType.isConst) s->isConst = true;
                if (!s->expr && t != tid::Error && (K(t) == TypeKind::Array || K(t) == TypeKind::DynArray)) {
                    // fixed-size arrays are zero-initialised (spec 5.6: `float distances[16];`)
                } else if (!s->expr) {
                    // `T x;` (DesignAdditions AU): allowed for plain value types; every read must be preceded by an assignment on all paths
                    const TypeKind k = t == tid::Error ? TypeKind::Error : K(t);
                    const bool plain = k == TypeKind::Bool || k == TypeKind::Int || k == TypeKind::UInt || k == TypeKind::Float ||
                                       k == TypeKind::String || k == TypeKind::Enum || k == TypeKind::Struct;
                    if (t == tid::Error) {
                    } else if (!plain || s->isConst) {
                        Err(DiagCode::MissingInitializer, s->loc, "variable '" + s->name + "' must be initialized at its declaration" + (s->isConst ? " (it is const)" : std::string(" (a '") + TN(t) + "' cannot be declared without a value)"));
                    } else {
                        s->unassigned = true;
                        ++daTracked_;
                    }
                } else {
                    if (s->expr->kind == EK::InitList) {
                        CheckInit(s->expr, t);
                    } else {
                        if (!s->exprChecked) {
                            allowedAwait_ = AwaitCandidate(s->expr) == s->expr.get() ? s->expr.get() : nullptr;
                            Check(s->expr);
                            allowedAwait_ = nullptr;
                        }
                        if (t != tid::Error) Coerce(s->expr, t);
                    }
                }
                s->type = t;
                s->local = DeclareLocal(s->name, t, s->isConst, s->loc);
                return;
            }
            case SK::Unpack: {
                std::vector<TypeId> el;
                bool ok = true;
                for (auto& p : s->unpack) {
                    TypeId t = ResolveType(p.type, false);
                    if (!ValidPayload(p.type, t, false, "an unpacked tuple element")) ok = false;
                    el.push_back(t);
                }
                if (el.size() > 8) { Err(DiagCode::InvalidDeclaration, s->loc, "a tuple can have at most 8 elements; use a struct"); ok = false; }
                allowedAwait_ = s->expr && s->expr->kind == EK::Group && s->expr->name != "branch" ? s->expr.get() : nullptr;
                Check(s->expr);
                allowedAwait_ = nullptr;
                TypeId tt = ok ? TupleOf(el) : tid::Error;
                if (tt != tid::Error) { if (!Coerce(s->expr, tt)) ok = false; } else ok = false;
                s->type = tt;
                s->unpackLocals.assign(s->unpack.size(), -1);
                for (size_t i = 0; i < s->unpack.size(); ++i) {
                    if (s->unpack[i].name == "_") continue;
                    s->unpackLocals[i] = DeclareLocal(s->unpack[i].name, el[i], s->unpack[i].type.isConst, s->unpack[i].loc);
                }
                (void)ok;
                return;
            }
            case SK::If:
                RequireBool(s->expr, "condition");
                CheckScoped(s->thenS);
                CheckScoped(s->elseS);
                return;
            case SK::While:
                RequireBool(s->expr, "condition");
                ++loopDepth_; ++breakDepth_;
                CheckScoped(s->thenS);
                --loopDepth_; --breakDepth_;
                return;
            case SK::DoWhile:
                ++loopDepth_; ++breakDepth_;
                CheckScoped(s->thenS);
                --loopDepth_; --breakDepth_;
                RequireBool(s->expr, "condition");
                return;
            case SK::For: {
                PushScope();
                if (s->init) CheckStmt(s->init);
                if (s->expr) RequireBool(s->expr, "condition");
                if (s->stepExpr) { Check(s->stepExpr); Finalize(s->stepExpr); }
                ++loopDepth_; ++breakDepth_;
                CheckScoped(s->thenS);
                --loopDepth_; --breakDepth_;
                PopScope();
                return;
            }
            case SK::Switch: CheckSwitch(s); return;
            case SK::Match: CheckMatch(s); return;
            case SK::Yield: Check(s->expr); return;
            case SK::Break:
                if (breakDepth_ == 0) Err(DiagCode::BreakOutsideLoop, s->loc, "'break' outside of a loop or switch");
                return;
            case SK::Continue:
                if (loopDepth_ == 0) Err(DiagCode::ContinueOutsideLoop, s->loc, "'continue' outside of a loop");
                return;
            case SK::Return: {
                if (deferDepth_ > 0) { Err(DiagCode::InvalidDefer, s->loc, "'return' is not allowed inside a cleanup block"); return; }
                if (!cur_) { Err(DiagCode::ReturnMismatch, s->loc, "'return' outside of a function"); return; }
                TypeId rt = cur_->ret;
                if (s->expr) {
                    allowedAwait_ = AwaitCandidate(s->expr) == s->expr.get() ? s->expr.get() : nullptr;
                    Check(s->expr);
                    allowedAwait_ = nullptr;
                    if (rt == tid::Void) {
                        if (s->expr->type != tid::Error) Err(DiagCode::ReturnMismatch, s->loc, "a void function cannot return a value");
                    } else Coerce(s->expr, rt);
                } else if (rt != tid::Void) {
                    Err(DiagCode::ReturnMismatch, s->loc, "function '" + cur_->name + "' must return a value of type '" + TN(rt) + "'");
                }
                return;
            }
            case SK::Defer: {
                if (!cur_ || inInit_) { Err(DiagCode::InvalidDefer, s->loc, "'defer' is only valid inside a function"); return; }
                if (deferDepth_ > 0) { Err(DiagCode::InvalidDefer, s->loc, "'defer' cannot be nested inside a cleanup block"); return; }
                int savedLoop = loopDepth_, savedBreak = breakDepth_;
                loopDepth_ = 0; breakDepth_ = 0;
                ++deferDepth_;
                CheckStmt(s->thenS);
                --deferDepth_;
                loopDepth_ = savedLoop; breakDepth_ = savedBreak;
                return;
            }
            case SK::Checkpoint: {
                if (!cur_ || !(cur_->flags & kFnCoroutine)) {
                    Err(DiagCode::DuplicateCheckpoint, s->loc, "'checkpoint' labels are only valid inside coroutines");
                    return;
                }
                FlushPendingCheckpoint();
                if (!checkpointNames_.insert(s->name).second) {
                    Err(DiagCode::DuplicateCheckpoint, s->loc, "duplicate checkpoint label '" + s->name + "' in function '" + cur_->name + "'");
                    return;
                }
                pendingCheckpoint_ = s->name;
                pendingCheckpointLoc_ = s->loc;
                return;
            }
        }
    }

    void CheckSwitch(StmtP& s) {
        TypeId st = Check(s->expr);
        if (st != tid::Error) {
            Finalize(s->expr);
            st = s->expr->type;
        }
        s->type = st;
        CheckSwitchBody(s, st, false);
    }

    // match over an Option / Result (patterns) or an enum / integer (labels, no fallthrough, must be exhaustive).
    void CheckMatch(StmtP& s) {
        TypeId st = Check(s->expr);
        if (st != tid::Error) {
            Finalize(s->expr);
            st = s->expr->type;
        }
        s->type = st;
        if (st != tid::Error) {
            if (const VariantInfo* vi = VariantOf(st)) { CheckMatchVariant(s, st, *vi); return; }
        }
        CheckSwitchBody(s, st, true);
    }

    void CheckMatchVariant(StmtP& s, TypeId st, const VariantInfo& vi) {
        ++breakDepth_;
        bool seen[2] = {false, false};   // [tag]
        bool hasDefault = false;
        for (SwitchCase& c : s->cases) {
            if (c.isDefault) {
                if (hasDefault) Err(DiagCode::DuplicateCase, c.loc, "duplicate 'default' label");
                hasDefault = true;
            }
            if (!c.labels.empty()) Err(DiagCode::TypeMismatch, c.labels[0]->loc, "a match over '" + TN(st) + "' takes patterns (" + (vi.kind == 1 ? "None, Some(x)" : "Ok(x), Error(e)") + "), not values");
            for (VariantPat& p : c.pats) {
                const bool optPat = p.name == "None" || p.name == "Some";
                if (optPat != (vi.kind == 1)) {
                    Err(DiagCode::TypeMismatch, p.loc, "pattern '" + p.name + "' does not apply to '" + TN(st) + "'; use " + (vi.kind == 1 ? "None or Some(x)" : "Ok(x) or Error(e)"));
                    continue;
                }
                p.tag = p.name == "Some" || p.name == "Ok";
                if (seen[p.tag ? 1 : 0]) Err(DiagCode::DuplicateCase, p.loc, "duplicate pattern '" + p.name + "'");
                seen[p.tag ? 1 : 0] = true;
                if (p.name == "None" && p.hasParens) Err(DiagCode::SyntaxError, p.loc, "'None' has no payload; write 'case None:'");
                if (!p.bind.empty()) {
                    if (c.pats.size() > 1) Err(DiagCode::SyntaxError, p.loc, "an arm that binds a value cannot be combined with other patterns");
                    TypeId pt = p.name == "Error" ? vi.e : vi.t;
                    if (pt == tid::Void) Err(DiagCode::InvalidDeclaration, p.loc, "'" + p.name + "' of '" + TN(st) + "' carries no value to bind");
                    p.payloadSlot = p.name == "Error" ? vi.errorSlot : vi.valueSlot;
                }
            }
            PushScope();
            for (VariantPat& p : c.pats) {
                if (p.bind.empty()) continue;
                TypeId pt = p.name == "Error" ? vi.e : vi.t;
                if (pt == tid::Void) continue;
                p.local = DeclareLocal(p.bind, pt, false, p.loc);
            }
            for (auto& b : c.body) {
                CheckStmt(b);
                if (b->kind != SK::Checkpoint) FlushPendingCheckpoint();
            }
            PopScope();
        }
        --breakDepth_;
        if (!hasDefault && !(seen[0] && seen[1]))
            Err(DiagCode::NonExhaustiveSwitch, s->loc, "match over '" + TN(st) + "' does not handle '" +
                (!seen[0] ? (vi.kind == 1 ? "None" : "Error") : (vi.kind == 1 ? "Some" : "Ok")) + "'; add the missing arm or a 'default'");
    }

    void CheckSwitchBody(StmtP& s, TypeId st, bool isMatch) {
        bool typeOk = st != tid::Error;
        const bool isStr = typeOk && st == tid::String;   // DesignAdditions AN: labels are string literals
        if (typeOk && !isStr && !types_.IsInteger(st) && K(st) != TypeKind::Enum) {
            Err(DiagCode::TypeMismatch, s->expr->loc, std::string(isMatch ? "match" : "switch") + " requires " +
                (isMatch ? "an Option, Result, enum, integer or string value" : "an integer, enum or string value") + " but found '" + TN(st) + "'");
            typeOk = false;
        }
        ++breakDepth_;
        std::set<int64_t> seen;
        std::set<std::string> seenStr;
        bool hasDefault = false;
        for (size_t ci = 0; ci < s->cases.size(); ++ci) {
            SwitchCase& c = s->cases[ci];
            if (c.isDefault) {
                if (hasDefault) Err(DiagCode::DuplicateCase, c.loc, "duplicate 'default' label");
                hasDefault = true;
            }
            for (const VariantPat& p : c.pats) Err(DiagCode::TypeMismatch, p.loc, "pattern '" + p.name + "' needs a match over an Option or Result");
            for (auto& lab : c.labels) {
                // DesignAdditions AO: a label may also be a `const` global (or an expression of constants). Evaluate on the unchecked
                // tree first (checking rewrites it); anything that is not constant falls back to the ordinary diagnostics below.
                bool constOk = false;
                int64_t cv = 0;
                std::string cs;
                if (typeOk && lab->kind != EK::IntLit && lab->kind != EK::StringLit) {
                    ++quiet_;
                    if (isStr) constOk = EvalConstString(*lab, cs);
                    else if (types_.IsInteger(st)) {
                        // a failed speculative evaluation must not leave `Failed` marks that would silence the diagnostics of a later array size
                        const auto saved = constGlobals_;
                        const bool savedBuilt = constGlobalsBuilt_;
                        constOk = EvalConstInt(*lab, cv);
                        if (!constOk) { constGlobals_ = saved; constGlobalsBuilt_ = savedBuilt; }
                    }
                    --quiet_;
                } else if (typeOk && lab->kind == EK::StringLit && isStr) { constOk = true; cs = lab->str; }
                Check(lab);
                if (lab->type == tid::Error || !typeOk) continue;
                if (isStr) {
                    if (constOk) {
                        if (!seenStr.insert(cs).second) Err(DiagCode::DuplicateCase, lab->loc, "duplicate case value \"" + cs + "\"");
                        c.strValues.push_back(cs);
                        continue;
                    }
                    if (!Coerce(lab, st)) continue;
                    Err(DiagCode::ConstantRequired, lab->loc, "a case label of a string switch must be a string literal or a string 'const' global (or a '+' of those)");
                    continue;
                }
                int64_t v = 0;
                if (constOk && lab->kind != EK::IntLit && lab->ref != Ref::EnumValue) {
                    if (!Fits(st, cv)) { Err(DiagCode::ConstantOutOfRange, lab->loc, "case value " + std::to_string(cv) + " does not fit in '" + TN(st) + "'"); continue; }
                    v = cv;
                } else {
                    if (!Coerce(lab, st)) continue;
                    if (lab->kind == EK::IntLit || lab->ref == Ref::EnumValue) v = lab->constValue;
                    else { Err(DiagCode::ConstantRequired, lab->loc, "case label must be a constant: an integer literal, an enumerator, an integer 'const' global or an expression of those"); continue; }
                }
                if (!seen.insert(v).second) Err(DiagCode::DuplicateCase, lab->loc, "duplicate case value " + std::to_string(v));
                c.values.push_back(v);
            }
            PushScope();
            for (auto& b : c.body) {
                CheckStmt(b);
                if (b->kind != SK::Checkpoint) FlushPendingCheckpoint();
            }
            PopScope();
            if (!isMatch && ci + 1 < s->cases.size() && !c.body.empty() && !EndsWithJump(*c.body.back()))
                sink_.Warning(DiagCode::SwitchFallthrough, c.loc, "this case falls through to the next one; add 'break' if that is not intended");
        }
        --breakDepth_;
        if (typeOk && K(st) == TypeKind::Enum && !hasDefault) {
            std::string missing;
            int count = 0;
            for (const auto& ev : types_.Get(st).enumerators) {
                if (!seen.count(ev.value)) {
                    if (count < 5) { if (count) missing += ", "; missing += ev.name; }
                    ++count;
                }
            }
            if (count > 0) {
                const std::string msg = std::string(isMatch ? "match" : "switch") + " over '" + TN(st) + "' does not handle " + std::to_string(count) + " enumerator(s): " + missing + (count > 5 ? ", ..." : "");
                if (isMatch) Err(DiagCode::NonExhaustiveSwitch, s->loc, msg + "; add the missing arms or a 'default'");
                else sink_.Warning(DiagCode::NonExhaustiveSwitch, s->loc, msg);
            }
        } else if (typeOk && isMatch && !hasDefault && K(st) != TypeKind::Enum) {
            Err(DiagCode::NonExhaustiveSwitch, s->loc, "a match over '" + TN(st) + "' needs a 'default' arm");
        }
    }

    // ---- function bodies and initialisers -----------------------------------------------------------------------
    void CheckFunctionBodies() {
        for (size_t i = 0; i < out_.funcs.size(); ++i) {
            FuncSym& f = out_.funcs[i];
            if (!f.decl || !f.decl->body) continue;
            cur_ = &f;
            inInit_ = false;
            scopes_.clear();
            checkpointNames_.clear();
            pendingCheckpoint_.clear();
            loopDepth_ = breakDepth_ = deferDepth_ = 0;
            groupCount_ = 0;
            allowedAwait_ = nullptr;
            PushScope();
            for (size_t p = 0; p < f.params.size(); ++p) scopes_.back()[f.locals[p].name] = static_cast<int32_t>(p);
            for (auto& st : f.decl->body->body) {
                CheckStmt(st);
                if (st->kind != SK::Checkpoint) FlushPendingCheckpoint();
            }
            FlushPendingCheckpoint();
            PopScope();
            if (daTracked_ > 0) { CheckDefiniteAssignment(*f.decl->body); daTracked_ = 0; }
            if (f.ret != tid::Void && !AlwaysReturns(*f.decl->body))
                Err(DiagCode::MissingReturn, f.decl->loc, "not all code paths of '" + f.name + "' return a value");
        }
        cur_ = nullptr;
    }

    void CheckGlobalInits() {
        for (auto& g : out_.globals) {
            if (!g.decl || !g.decl->init) continue;
            cur_ = nullptr;
            inInit_ = true;
            scopes_.clear();
            allowedAwait_ = nullptr;
            if (g.decl->init->kind == EK::InitList) { CheckInit(g.decl->init, g.type); continue; }
            Check(g.decl->init);
            if (g.decl->init->type != tid::Error && g.type != tid::Error) Coerce(g.decl->init, g.type);
        }
        inInit_ = false;
    }

    // ---- effects ----------------------------------------------------------------------------------------------------
    void Effects() {
        // Checks that only involve direct facts run before propagation so that one mistake yields one diagnostic.
        for (auto& f : out_.funcs) {
            if (f.flags & kFnPure) {
                if (f.readsGlobals || f.writesGlobals || f.usesExtern)
                    Err(DiagCode::PureViolation, f.firstGlobalUse, "pure function '" + f.name + "' accesses instance or engine state");
                if (f.callsImpureNative)
                    Err(DiagCode::PureViolation, f.firstImpureCall, "pure function '" + f.name + "' calls native '" + f.impureWhy + "' which is not pure");
                for (const auto& ed : f.callees) {
                    const FuncSym& c = out_.funcs[static_cast<size_t>(ed.callee)];
                    if (!(c.flags & kFnPure))
                        Err(DiagCode::PureViolation, ed.loc, "pure function '" + f.name + "' calls non-pure function '" + c.name + "'");
                }
            }
            if (f.flags & kFnDeterministic) {
                if (f.callsNondetNative)
                    Err(DiagCode::PureViolation, f.firstNondetCall, "deterministic function '" + f.name + "' calls native '" + f.nondetWhy + "' which is not deterministic");
                for (const auto& ed : f.callees) {
                    const FuncSym& c = out_.funcs[static_cast<size_t>(ed.callee)];
                    if (!(c.flags & (kFnPure | kFnDeterministic)))
                        Err(DiagCode::PureViolation, ed.loc, "deterministic function '" + f.name + "' calls function '" + c.name + "' which is neither pure nor deterministic");
                }
            }
        }
        // propagate over ordinary (synchronous) call edges
        bool changed = true;
        int guard = 0;
        while (changed && guard++ < 1000) {
            changed = false;
            for (auto& f : out_.funcs) {
                for (const auto& ed : f.callees) {
                    const FuncSym& c = out_.funcs[static_cast<size_t>(ed.callee)];
                    auto merge = [&](bool cv, bool& fv, SourceLoc& floc, std::string& fwhy, const std::string& cwhy) {
                        if (cv && !fv) {
                            fv = true;
                            if (!floc.line) { floc = ed.loc; fwhy = "'" + c.name + "'" + (cwhy.empty() ? "" : " (via " + cwhy + ")"); }
                            changed = true;
                        }
                    };
                    std::string none;
                    merge(c.readsGlobals, f.readsGlobals, f.firstGlobalUse, none, none);
                    merge(c.writesGlobals, f.writesGlobals, f.firstGlobalUse, none, none);
                    merge(c.usesExtern, f.usesExtern, f.firstGlobalUse, none, none);
                    merge(c.callsUnsafeNative, f.callsUnsafeNative, f.firstUnsafeCall, f.unsafeWhy, c.unsafeWhy);
                    merge(c.callsImpureNative, f.callsImpureNative, f.firstImpureCall, f.impureWhy, c.impureWhy);
                    merge(c.callsNondetNative, f.callsNondetNative, f.firstNondetCall, f.nondetWhy, c.nondetWhy);
                }
            }
        }
        for (changed = true, guard = 0; changed && guard++ < 1000;) {
            changed = false;
            for (auto& f : out_.funcs)
                for (const auto& ed : f.callees)
                    for (int32_t g : out_.funcs[static_cast<size_t>(ed.callee)].gwrites)
                        if (f.gwrites.insert(g).second) changed = true;
        }
        for (const auto& pc : pendingRefChecks_) {
            const FuncSym& callee = out_.funcs[static_cast<size_t>(pc.callee)];
            for (int32_t g : pc.globals) {
                if (!callee.gwrites.count(g)) continue;
                Err(DiagCode::InvalidOperands, pc.loc, "'" + pc.fname + "' modifies global '" + out_.globals[static_cast<size_t>(g)].name +
                    "' while an argument that refers to it is passed by reference; pass a local copy instead");
                break;
            }
        }
        for (auto& f : out_.funcs) {
            if (!(f.flags & kFnSafe)) continue;
            if (f.readsGlobals || f.writesGlobals)
                Err(DiagCode::WorkerUnsafe, f.firstGlobalUse, "'async safe' coroutine '" + f.name + "' accesses per-instance globals, which are owner-thread state");
            else if (f.usesExtern)
                Err(DiagCode::WorkerUnsafe, f.firstGlobalUse, "'async safe' coroutine '" + f.name + "' accesses an extern global, which is engine state");
            if (f.callsUnsafeNative)
                Err(DiagCode::WorkerUnsafe, f.firstUnsafeCall, "'async safe' coroutine '" + f.name + "' calls '" + f.unsafeWhy + "', which is not registered as worker-safe");
            for (const auto& ed : f.spawnees) {
                const FuncSym& c = out_.funcs[static_cast<size_t>(ed.callee)];
                if (!(c.flags & kFnSafe))
                    Err(DiagCode::WorkerUnsafe, ed.loc, "'async safe' coroutine '" + f.name + "' starts coroutine '" + c.name + "' which is not 'async safe'");
            }
        }
    }

public:
    // ---- language service queries (see SemaSession) ----------------------------------------------------------------------
    // Diagnostics produced while answering a query are collected into the result and removed from the sink again.
    struct QuerySink {
        Checker& c; size_t d0; uint32_t e0;
        explicit QuerySink(Checker& ch) : c(ch), d0(ch.sink_.diags.size()), e0(ch.sink_.errors) {}
        bool Collect(std::string& error, std::vector<std::string>* notes, DiagCode* code = nullptr) {
            bool any = false;
            for (size_t i = d0; i < c.sink_.diags.size(); ++i) {
                if (c.sink_.diags[i].severity != Severity::Error) continue;
                if (!any) { error = c.sink_.diags[i].message; if (notes) *notes = c.sink_.diags[i].notes; if (code) *code = c.sink_.diags[i].code; any = true; }
            }
            return any;
        }
        ~QuerySink() { c.sink_.diags.resize(d0); c.sink_.errors = e0; }
    };

    std::vector<std::pair<std::string, std::string>> LsExcludedNatives() const {
        std::vector<std::pair<std::string, std::string>> r;
        for (const NativeSig& s : nativeSigs_) if (!s.ok && s.fn) r.emplace_back(s.fn->name, s.why);
        return r;
    }
    bool LsCanonical(const std::string& text, std::string& out, std::string& err) {
        QuerySink q(*this);
        DiagSink tmp;
        TypeSyntax ts;
        if (!ParseTypeText(text, ts, tmp)) { err = tmp.diags.empty() ? "'" + text + "' is not a type" : tmp.diags[0].message; return false; }
        const TypeId t = ResolveType(ts, true);
        if (t == tid::Error) { if (!q.Collect(err, nullptr)) err = "unknown type '" + text + "'"; return false; }
        out = TN(t);
        return true;
    }

    LsSnippetResult LsCheck(const LsSnippet& snip) {
        LsSnippetResult r;
        QuerySink q(*this);
        FuncSym scratch;
        scratch.name = "$query";
        auto setup = [&]() -> bool {
            cur_ = &scratch; inInit_ = false; scopes_.clear(); loopDepth_ = breakDepth_ = deferDepth_ = 0; allowedAwait_ = nullptr;
            PushScope();
            for (const auto& l : snip.locals) {
                std::string canon, err;
                if (!LsCanonical(l.second, canon, err)) { r.error = err; return false; }
                DeclareLocal(l.first, ResolveCanonical(canon), false, SourceLoc());
            }
            return true;
        };
        auto cleanup = [&]() { cur_ = nullptr; scopes_.clear(); };
        for (int attempt = 0; attempt < 2; ++attempt) {
            if (!setup()) { cleanup(); return r; }
            DiagSink tmp;
            ExprP ex = ParseExpressionText(snip.text, tmp);
            if (!ex || tmp.HasErrors()) { r.error = tmp.diags.empty() ? "syntax error" : tmp.diags[0].message; cleanup(); return r; }
            const size_t before = sink_.diags.size();
            TypeId t;
            if (attempt == 0) t = Check(ex);
            else t = ex->kind == EK::Call ? CheckCall(ex, CallCtx::Spawn) : Check(ex);
            bool ctxProblem = false;
            if (t == tid::Error || sink_.errors != q.e0) {
                std::string msg;
                DiagCode code = DiagCode::None;
                std::vector<std::string> notes;
                for (size_t i = before; i < sink_.diags.size(); ++i)
                    if (sink_.diags[i].severity == Severity::Error) { msg = sink_.diags[i].message; notes = sink_.diags[i].notes; code = sink_.diags[i].code; break; }
                ctxProblem = code == DiagCode::CoroutineCallContext;
                if (ctxProblem && attempt == 0) { sink_.diags.resize(q.d0); sink_.errors = q.e0; cleanup(); continue; }   // a coroutine / async native: ask again as `spawn`
                r.error = msg.empty() ? "the expression does not type check" : msg;
                r.notes = notes;
                cleanup();
                return r;
            }
            if (ex->isPoly && !Finalize(ex)) { r.error = "the expression has no determinable type"; cleanup(); return r; }
            r.ok = true;
            r.type = TN(ex->type);
            if (ex->kind == EK::Call) {
                for (const auto& a : ex->args) r.argTypes.push_back(TN(a->type));
                if (ex->ref == Ref::Function && ex->index >= 0) {
                    const FuncSym& fs = out_.funcs[static_cast<size_t>(ex->index)];
                    r.funcIndex = ex->index;
                    r.coroutine = (fs.flags & kFnCoroutine) != 0;
                    r.type = TN(fs.ret);
                } else if (ex->ref == Ref::Native && ex->index >= 0 && static_cast<size_t>(ex->index) < out_.nativeFns.size()) {
                    r.native = out_.nativeFns[static_cast<size_t>(ex->index)];
                    r.async = r.native->async != nullptr;
                    for (size_t i = 0; i < nativeSigs_.size(); ++i) if (nativeSigs_[i].fn == r.native) { r.type = TN(nativeSigs_[i].ret); break; }
                }
            }
            cleanup();
            return r;
        }
        cleanup();
        return r;
    }

    bool LsConvertible(const std::string& from, const std::string& toCanon, std::string& why) {
        QuerySink q(*this);
        FuncSym scratch;
        scratch.name = "$query";
        cur_ = &scratch; inInit_ = false; scopes_.clear(); PushScope();
        bool result = false;
        do {
            const TypeId to = ResolveCanonical(toCanon);
            ExprP ex;
            DiagSink tmp;
            if (from == "null") ex = ParseExpressionText("null", tmp);
            else {
                std::string fc, err;
                if (!LsCanonical(from, fc, err)) { why = err; break; }
                DeclareLocal("lsvalue", ResolveCanonical(fc), false, SourceLoc());
                ex = ParseExpressionText("lsvalue", tmp);
            }
            if (!ex) { why = "internal: cannot build the query"; break; }
            const TypeId t = Check(ex);
            if (t == tid::Error) { why = "the source type is not usable"; break; }
            result = (ex->type == to && !ex->isPoly) || Rank(*ex, to) < kRankNone;
            if (!result) why = "'" + (from == "null" ? std::string("null") : TN(t)) + "' does not convert implicitly to '" + TN(to) + "'";
        } while (false);
        cur_ = nullptr; scopes_.clear();
        return result;
    }

    // A canonical type name (as TN prints it) back to its id, creating Option / Result / tuple / array types on demand.
    TypeId ResolveCanonical(const std::string& name) {
        const TypeId f = types_.Find(name);
        if (f != tid::Error) return f;
        std::string c, err;
        DiagSink tmp;
        TypeSyntax ts;
        if (!ParseTypeText(name, ts, tmp)) return tid::Error;
        return ResolveType(ts, true);
    }
};

}  // namespace


struct SemaSession::Impl {
    Unit unit;
    SemaOut out;
    DiagSink& sink;
    std::shared_ptr<void> holder;   // the Checker (its type has internal linkage, so it is held type-erased)
    bool ok = false;
    Impl(Unit&& u, const NativeRegistry& r, DiagSink& s) : unit(std::move(u)), sink(s) {
        auto c = std::make_shared<Checker>(unit, r, s, out);
        ok = c->Run();
        holder = std::move(c);
    }
    Checker& C() const { return *static_cast<Checker*>(holder.get()); }
};
SemaSession::SemaSession(Unit&& unit, const NativeRegistry& registry, DiagSink& sink) : impl_(new Impl(std::move(unit), registry, sink)) {}
SemaSession::~SemaSession() = default;
bool SemaSession::Ok() const { return impl_->ok; }
const Unit& SemaSession::GetUnit() const { return impl_->unit; }
const SemaOut& SemaSession::Out() const { return impl_->out; }
bool SemaSession::Canonical(const std::string& text, std::string& canonical, std::string& error) { return impl_->C().LsCanonical(text, canonical, error); }
bool SemaSession::Convertible(const std::string& from, const std::string& to, std::string& why) {
    std::string toCanon;
    if (!impl_->C().LsCanonical(to, toCanon, why)) return false;
    return impl_->C().LsConvertible(from, toCanon, why);
}
std::vector<std::pair<std::string, std::string>> SemaSession::ExcludedNatives() const { return impl_->C().LsExcludedNatives(); }
LsSnippetResult SemaSession::Check(const LsSnippet& snippet) { return impl_->C().LsCheck(snippet); }

bool Analyze(Unit& unit, const NativeRegistry& registry, DiagSink& sink, SemaOut& out) {
    Checker c(unit, registry, sink, out);
    return c.Run();
}

}  // namespace detail
}  // namespace rscript
