// rscript_aotc_flow.cpp - Native AOT generator: bytecode -> variables with C++ types (see rscript_aotc_flow.h).
#include "rscript_aotc_flow.h"

#include <algorithm>
#include <functional>

namespace rscript::aot::gen {

using ::rscript::detail::ImmKind;

namespace {

constexpr TypeId kMixed = 0xFFFFFFFFu;      // a web whose definitions have different script types
constexpr uint32_t kMaxCppArray = 512;      // slots of a run-time indexed local array that may live on the C++ stack
constexpr uint32_t kMaxSignature = 64;      // parameter or result slots of a function that is called like a C++ function

// "Name(A,B<C,D>)->R" -> parameter type names and result.
bool SplitSignature(const std::string& sig, std::vector<std::string>& params, std::string& ret) {
    const size_t arrow = sig.rfind(")->");
    if (arrow == std::string::npos) return false;
    ret = sig.substr(arrow + 3);
    int depth = 0;
    size_t open = arrow;
    for (size_t i = arrow + 1; i-- > 0;) {   // the parenthesis that matches the one before "->"
        if (sig[i] == ')') ++depth;
        if (sig[i] == '(' && --depth == 0) { open = i; break; }
    }
    if (open == arrow) return false;
    std::string cur;
    depth = 0;
    for (size_t i = open + 1; i < arrow; ++i) {
        const char c = sig[i];
        if (c == '<' || c == '(' || c == '[') ++depth;
        if ((c == '>' && sig[i - 1] != '-') || c == ')' || c == ']') --depth;
        if (c == ',' && depth == 0) { params.push_back(cur); cur.clear(); } else cur += c;
    }
    if (!cur.empty()) params.push_back(cur);
    return true;
}

// The engine's own math natives that aot::lib defines inline. They are registered by every Engine before anything else, so this signature
// always means this function.
const char* LibFunction(const std::string& sig) {
    static const char* const kUnary[] = {"Sqrt", "Sin", "Cos", "Tan", "Asin", "Acos", "Atan", "Exp", "Log", "Floor", "Ceil", "Round", "Trunc"};
    static const char* const kBinary[] = {"Atan2", "Pow", "Fmod"};
    static const char* const kTest[] = {"IsNaN", "IsFinite"};
    for (const char* n : kUnary) if (sig == std::string(n) + "(float)->float" || sig == std::string(n) + "(double)->double") return n;
    for (const char* n : kBinary) if (sig == std::string(n) + "(float,float)->float" || sig == std::string(n) + "(double,double)->double") return n;
    for (const char* n : kTest) if (sig == std::string(n) + "(float)->bool" || sig == std::string(n) + "(double)->bool") return n;
    if (sig == "Rand64Advance(uint64)->uint64") return "Rand64Advance";
    if (sig == "Rand64Mix(uint64)->uint64") return "Rand64Mix";
    return nullptr;
}

TypeId JoinType(TypeId a, TypeId b) { return a == 0 ? b : b == 0 || a == b ? a : kMixed; }

class BitSet {
public:
    explicit BitSet(size_t n = 0) : w_((n + 63) / 64, 0) {}
    bool Test(size_t i) const { return (w_[i >> 6] >> (i & 63)) & 1u; }
    void Set(size_t i) { w_[i >> 6] |= 1ull << (i & 63); }
    void Clear(size_t i) { w_[i >> 6] &= ~(1ull << (i & 63)); }
    // this = use | (out & ~def); true when it changed
    bool Transfer(const BitSet& use, const BitSet& out, const BitSet& def) {
        bool ch = false;
        for (size_t k = 0; k < w_.size(); ++k) { const uint64_t v = use.w_[k] | (out.w_[k] & ~def.w_[k]); if (v != w_[k]) { w_[k] = v; ch = true; } }
        return ch;
    }
    void Or(const BitSet& o) { for (size_t k = 0; k < w_.size(); ++k) w_[k] |= o.w_[k]; }
    template <class F> void Each(F f) const {
        for (size_t k = 0; k < w_.size(); ++k) for (uint64_t v = w_[k]; v;) { uint32_t b = 0; while (!((v >> b) & 1u)) ++b; f(static_cast<uint32_t>(k * 64 + b)); v &= v - 1; }
    }
private:
    std::vector<uint64_t> w_;
};

}  // namespace

// One leaf per slot of a script type.
std::vector<Leaf> SlotLeaves(const TypeTable& types, TypeId t) {
    std::vector<Leaf> r;
    if (t == tid::Void) return r;
    r.resize(types.Slots(t));
    std::vector<StructLeaf> leaves;
    types.Leaves(t, leaves);
    for (const StructLeaf& l : leaves) if (l.slot < r.size()) r[l.slot] = {TyOf(types, l.type), l.type};
    return r;
}

Ty JoinTy(Ty a, Ty b) {
    if (a == b || b == Ty::None) return a;
    if (a == Ty::None) return b;
    return a == Ty::Ref || b == Ty::Ref ? Ty::Ref : Ty::Raw;
}

namespace {
uint32_t TyBit(Ty t) { return 1u << static_cast<uint32_t>(t); }
bool Narrow(Ty t) { return t == Ty::Bool || t == Ty::F32 || (IsInt(t) && t != Ty::I64 && t != Ty::U64); }   // holds less than a whole slot
// The narrow types that cannot hold these slot bits (a set of TyBit).
uint32_t Misfits(uint64_t bits) {
    uint32_t r = 0;
    auto check = [&](Ty t, bool fits) { if (!fits) r |= TyBit(t); };
    const int64_t s = static_cast<int64_t>(bits);
    check(Ty::Bool, bits <= 1);
    check(Ty::I8, s >= INT8_MIN && s <= INT8_MAX);
    check(Ty::I16, s >= INT16_MIN && s <= INT16_MAX);
    check(Ty::I32, s >= INT32_MIN && s <= INT32_MAX);
    check(Ty::U8, bits <= UINT8_MAX);
    check(Ty::U16, bits <= UINT16_MAX);
    check(Ty::U32, bits <= UINT32_MAX);
    check(Ty::F32, bits <= UINT32_MAX);   // a float keeps the upper half of its slot zero
    return r;
}
}  // namespace

Ty TyOf(const TypeTable& types, TypeId t) {
    if (t >= tid::Bool && t <= tid::F64) return static_cast<Ty>(t);
    const TypeDesc& d = types.Get(t);
    switch (d.kind) {
        case TypeKind::Bool: return Ty::Bool;
        case TypeKind::Enum: return TyOf(types, d.underlying);
        case TypeKind::String: case TypeKind::DynArray: return Ty::Ref;
        case TypeKind::Handle: case TypeKind::Task: case TypeKind::Callback: return Ty::Raw;
        default: return Ty::None;
    }
}

bool IsJump(uint16_t op) { return ::rscript::detail::Describe(op).imm == ImmKind::Jump; }
bool IsAwait(Op op) { return op == Op::AwaitTime || op == Op::AwaitFrames || op == Op::AwaitTask || op == Op::AwaitCall || op == Op::AwaitAny; }
bool IsTerminator(Op op) { return op == Op::Jmp || op == Op::Ret || op == Op::RetN || op == Op::RetV || op == Op::Trap; }

ModuleInfo::ModuleInfo(const Module& module, const NativeRegistry* registry) : m(module) {
    arrayOf.assign(m.types.types.size(), 0);
    for (size_t t = 0; t < m.types.types.size(); ++t)
        if (m.types.types[t].kind == TypeKind::DynArray && arrayOf[m.types.types[t].elem] == 0) arrayOf[m.types.types[t].elem] = static_cast<TypeId>(t);
    globals.resize(m.numGlobalSlots);
    for (const GlobalInfo& g : m.globals) {
        if (g.flags & kGlobalExtern) continue;
        const std::vector<Leaf> leaves = SlotLeaves(m.types, g.type);
        for (size_t i = 0; i < leaves.size() && g.slot + i < globals.size(); ++i) globals[g.slot + i] = leaves[i];
    }
    for (const NativeRef& n : m.natives) {
        NativeSig s;
        std::vector<std::string> params;
        std::string ret;
        const NativeFunction* nf = registry ? registry->FindBySignature(n.signature) : nullptr;
        if (nf) { params = nf->paramTypes; ret = nf->retType; s.known = true; }
        else s.known = SplitSignature(n.signature, params, ret);
        for (const std::string& p : params) {
            if (p.compare(0, 8, "callback") == 0) { s.args.push_back({Ty::Raw, 0}); continue; }
            const TypeId t = m.types.Find(p);
            if (t == tid::Error) { s.known = false; break; }
            for (const Leaf& l : SlotLeaves(m.types, t)) s.args.push_back(l);
        }
        if (s.known && ret != "void") {
            const TypeId t = m.types.Find(ret);
            if (t == tid::Error) s.known = false; else s.rets = SlotLeaves(m.types, t);
        }
        for (const Leaf& l : s.rets) if (l.ty == Ty::Ref || l.ty == Ty::None) s.newRefs = true;
        if (nf) {
            const NativeInfo& i = nf->info;
            // Natives that only compute, allocate, or read the world from any thread cannot call back into the script.
            const bool quiet = i.pure || (i.effects & ~static_cast<uint32_t>(kFxAlloc)) == 0 || (i.domain == ThreadDomain::Any && i.effects == kFxReadsWorld);
            s.owner = i.domain != ThreadDomain::Any;
            s.mutates = !quiet;
            s.collects = !quiet || s.newRefs;
        }
        if (const char* lib = LibFunction(n.signature)) { s.lib = lib; s.collects = s.mutates = s.owner = false; }
        if (n.name == "ToString" && s.known && s.args.size() == 1 && (IsInt(s.args[0].ty) || IsFloat(s.args[0].ty) || s.args[0].ty == Ty::Bool) && s.args[0].type <= tid::F64 && s.args[0].type != 0) {
            s.toString = s.owner = s.newRefs = s.collects = true;
            s.mutates = false;
        }
        natives.push_back(std::move(s));
    }
    for (const FunctionInfo& f : m.functions) {
        FuncSig s;
        for (const TypeId t : f.params) s.params.push_back({TyOf(m.types, t), t});
        s.rets = SlotLeaves(m.types, f.ret);
        s.declaredRets = static_cast<uint32_t>(s.rets.size());
        s.rets.resize(s.rets.size() + f.outSlots);
        // which functions get a C++ body
        s.native = f.cleanups.empty() && f.codeEnd > f.codeStart && f.codeEnd <= m.code.size();
        for (uint32_t pc = f.codeStart; s.native && pc < f.codeEnd; ++pc) {
            const Instr& i = m.code[pc];
            const Op op = static_cast<Op>(i.op);
            if (i.op >= static_cast<uint16_t>(Op::OpCount) || op == Op::DeferPush || op == Op::DeferRun || op == Op::DeferEnd) s.native = false;
            else if (IsJump(i.op) && (i.imm < static_cast<int32_t>(f.codeStart) || i.imm >= static_cast<int32_t>(f.codeEnd))) s.native = false;
            else if ((op == Op::CallN || op == Op::StartNative) && !natives[static_cast<size_t>(i.imm)].known) s.native = false;
        }
        for (const ResumePoint& r : f.resumes) if (r.pc < f.codeStart || r.pc >= f.codeEnd) s.native = false;
        s.direct = s.native && !f.IsCoroutine() && s.params.size() <= kMaxSignature && s.rets.size() <= kMaxSignature;
        s.collects = s.mutates = s.owner = !s.native;
        funcs.push_back(std::move(s));
    }
    for (bool changed = true; changed;) {   // what a function does includes what its callees do
        changed = false;
        for (size_t i = 0; i < m.functions.size(); ++i) {
            FuncSig& s = funcs[i];
            for (uint32_t pc = m.functions[i].codeStart; s.native && pc < m.functions[i].codeEnd; ++pc) {
                const Instr& in = m.code[pc];
                if (!s.collects && MayCollect(in)) s.collects = changed = true;
                if (!s.mutates && MayMutate(in)) s.mutates = changed = true;
                if (!s.owner && OwnerOnly(in)) s.owner = changed = true;
            }
        }
    }
}

void Flow::Analyze() {
    nodes.clear(); blocks.clear(); webs.clear(); regions.clear(); views.clear();
    needsFrame = fi_.IsCoroutine();
    BuildNodes();
    FindRegions();
    BuildBlocks();
    BuildWebs();
    InferTypes();
    FuseText();
    PlaceViews();
    PlaceHomes();
}

// ---------------------------------------------------------------------------------------------------------------------
// Instructions -> scalar operations
// ---------------------------------------------------------------------------------------------------------------------
void Flow::BuildNodes() {
    const uint32_t n = fi_.codeEnd - fi_.codeStart;
    // reachable instructions
    std::vector<char> reach(n, 0);
    std::vector<uint32_t> work{0};
    auto go = [&](uint32_t i) { if (i < n && !reach[i]) { reach[i] = 1; work.push_back(i); } };
    reach[0] = 1;
    while (!work.empty()) {
        const uint32_t i = work.back();
        work.pop_back();
        const Instr& in = m_.code[fi_.codeStart + i];
        if (IsJump(in.op)) go(static_cast<uint32_t>(in.imm) - fi_.codeStart);
        if (!IsTerminator(static_cast<Op>(in.op))) go(i + 1);   // an await continues at its resume point, the next instruction
    }
    nodeAt_.assign(n + 1, 0);
    for (uint32_t i = 0; i < n; ++i) {
        nodeAt_[i] = static_cast<uint32_t>(nodes.size());
        if (!reach[i]) continue;
        const Instr& in = m_.code[fi_.codeStart + i];
        auto lane = [&](Op op, uint32_t a, uint32_t b, uint32_t c, int32_t imm) {
            Node x;
            x.in.op = static_cast<uint16_t>(op);
            x.in.a = static_cast<uint16_t>(a); x.in.b = static_cast<uint16_t>(b); x.in.c = static_cast<uint16_t>(c);
            x.in.imm = imm;
            x.pc = fi_.codeStart + i;
            nodes.push_back(std::move(x));
        };
        switch (static_cast<Op>(in.op)) {   // the lanes run one after the other, each reading what the previous ones wrote
            case Op::MovN: for (uint32_t k = 0; k < in.c; ++k) lane(Op::Mov, in.a + k, in.b + k, 0, 0); break;
            case Op::VAdd: for (uint32_t k = 0; k < static_cast<uint32_t>(in.imm); ++k) lane(Op::Add_F32, in.a + k, in.b + k, in.c + k, 0); break;
            case Op::VSub: for (uint32_t k = 0; k < static_cast<uint32_t>(in.imm); ++k) lane(Op::Sub_F32, in.a + k, in.b + k, in.c + k, 0); break;
            case Op::VMul: for (uint32_t k = 0; k < static_cast<uint32_t>(in.imm); ++k) lane(Op::Mul_F32, in.a + k, in.b + k, in.c + k, 0); break;
            case Op::VDiv: for (uint32_t k = 0; k < static_cast<uint32_t>(in.imm); ++k) lane(Op::Div_F32, in.a + k, in.b + k, in.c + k, 0); break;
            case Op::VAddK: for (uint32_t k = 0; k < in.c; ++k) lane(Op::FAddK, in.a + k, in.b + k, 0, in.imm); break;
            case Op::VSubK: for (uint32_t k = 0; k < in.c; ++k) lane(Op::FSubK, in.a + k, in.b + k, 0, in.imm); break;
            case Op::VMulK: for (uint32_t k = 0; k < in.c; ++k) lane(Op::FMulK, in.a + k, in.b + k, 0, in.imm); break;
            case Op::VDivK: for (uint32_t k = 0; k < in.c; ++k) lane(Op::FDivK, in.a + k, in.b + k, 0, in.imm); break;
            default: lane(static_cast<Op>(in.op), in.a, in.b, in.c, in.imm); break;
        }
    }
    nodeAt_[n] = static_cast<uint32_t>(nodes.size());
    leader_.assign(nodes.size() + 1, 0);
    if (!nodes.empty()) leader_[0] = 1;
    for (size_t i = 0; i < nodes.size(); ++i) {
        const Op op = static_cast<Op>(nodes[i].in.op);
        if (IsJump(nodes[i].in.op)) leader_[nodeAt_[static_cast<uint32_t>(nodes[i].in.imm) - fi_.codeStart]] = 1;
        if (IsJump(nodes[i].in.op) || IsTerminator(op) || IsAwait(op)) leader_[i + 1] = 1;
    }
}

// The registers an operation reads and writes, in operand order. A register it may or may not write is both read and written.
// Registers of indexed accesses (LdRA, LdIdx ...) are not listed: those are in regions.
void Flow::Effects(const Node& n, std::vector<Rng>& use, std::vector<Rng>& def) const {
    use.clear();
    def.clear();
    const Instr& in = n.in;
    const Op op = static_cast<Op>(in.op);
    auto u = [&](uint32_t r, uint32_t c = 1) { if (c) use.push_back({r, c}); };
    auto d = [&](uint32_t r, uint32_t c = 1) { if (c) def.push_back({r, c}); };
    auto resume = [&](uint32_t index) {   // what a snapshot of the suspended coroutine stores, and the result that arrives
        const ResumePoint& r = fi_.resumes[index];
        for (const FrameField& f : r.live) u(f.reg);
        if (r.hasDst) d(r.dst, r.wait == WaitKind::Any ? 1u : std::max(1u, m_.types.Slots(r.resultType)));
    };
    switch (op) {
        case Op::Nop: case Op::Jmp: case Op::RetV: case Op::Trap: return;
        case Op::LoadK: case Op::LoadI: case Op::LoadStr: case Op::LoadG: case Op::LoadX: d(in.a); return;
        case Op::StoreG: case Op::StoreX: case Op::JmpF: case Op::JmpT: case Op::Ret: u(in.a); return;
        case Op::JEqK: case Op::JNeK: case Op::JLtKS: case Op::JLeKS: case Op::JGtKS: case Op::JGeKS: case Op::JLtKU: case Op::JLeKU: case Op::JGtKU: case Op::JGeKU:
        case Op::FJLtK: case Op::FJLeK: case Op::FJGtK: case Op::FJGeK: case Op::FJNLtK: case Op::FJNLeK: case Op::FJNGtK: case Op::FJNGeK: u(in.a); return;
        case Op::Mov: case Op::Cvt: case Op::Not: case Op::BAndK: case Op::BOrK: case Op::BXorK: case Op::FAddK: case Op::FSubK: case Op::FMulK: case Op::FDivK:
        case Op::IdxMul: case Op::ArrLen: case Op::ArrCopy: u(in.b); d(in.a); return;
        case Op::BAnd: case Op::BOr: case Op::BXor: case Op::Concat: case Op::EqStr: case Op::NeStr: case Op::ArrOff: case Op::ArrLd: case Op::ArrGet: case Op::ArrLdF:
            u(in.b); u(in.c); d(in.a); return;
        case Op::ConcatN: u(in.b, in.c); d(in.a); return;
        case Op::Call: {
            const FuncSig& f = mi_.funcs[static_cast<size_t>(in.imm)];
            u(in.a, static_cast<uint32_t>(f.params.size()));
            d(in.a, static_cast<uint32_t>(f.rets.size()));
            return;
        }
        case Op::CallN: {
            const NativeSig& f = mi_.natives[static_cast<size_t>(in.imm)];
            u(in.a, static_cast<uint32_t>(f.args.size()));
            d(in.a, static_cast<uint32_t>(f.rets.size()));
            return;
        }
        case Op::RetN: u(in.a, in.b); return;
        case Op::LdIdx: case Op::LdGIdx: case Op::LdGA: case Op::LdRA: u(in.c); d(in.a); return;
        case Op::StIdx: case Op::StGIdx: case Op::StGA: case Op::StRA: u(in.a); u(in.c); return;
        case Op::ArrSt: case Op::ArrPut: case Op::ArrStF: u(in.a); u(in.b); u(in.c); return;
        case Op::ArrLdN: u(in.b); u(in.c); d(in.a, static_cast<uint32_t>(in.imm)); return;
        case Op::ArrStN: u(in.a, static_cast<uint32_t>(in.imm)); u(in.b); u(in.c); return;
        case Op::SpanIdx: u(in.b, 3); u(in.c); d(in.a); return;
        case Op::SpanFill: u(in.a, 3); u(in.b, static_cast<uint32_t>(in.imm)); return;
        case Op::SpanCopy: u(in.a, 3); u(in.b, 3); return;
        case Op::SpanSlice: u(in.b, 3); u(in.c, 2); d(in.a, 3); return;
        case Op::ArrAdd: u(in.a); u(in.b, static_cast<uint32_t>(in.imm & ::rscript::detail::kArrStrideMask)); d(in.a); return;
        case Op::ArrRemove: u(in.a); u(in.b); return;
        case Op::ArrClear: u(in.a); return;
        case Op::ArrReserve: u(in.a); u(in.b); return;
        case Op::ArrResize: u(in.a); u(in.b); d(in.a); return;
        case Op::ArrFree: u(in.a); d(in.a); return;
        case Op::ArrAlgo: {
            using namespace ::rscript::detail;
            const uint32_t sub = in.c & 0xFFu, stride = static_cast<uint32_t>(in.imm & kArrStrideMask);
            u(in.a);
            switch (sub) {
                case kAlgoInsert: u(in.b, 1 + stride); d(in.a); break;
                case kAlgoSwapRemove: u(in.b); break;
                case kAlgoSwap: case kAlgoRemoveRange: u(in.b, 2); break;
                case kAlgoAddRange: u(in.b, 3); d(in.a); break;
                case kAlgoIndexOf: case kAlgoContains: case kAlgoRemove: case kAlgoMapGet: case kAlgoMapRemove: case kAlgoMapHas: u(in.b); d(in.b); break;
                case kAlgoSum: case kAlgoMin: case kAlgoMax: d(in.b); break;
                case kAlgoMapSet: u(in.b, stride); d(in.a); break;
                case kAlgoMapTryGet: u(in.b); d(in.b, stride); break;
                default: break;
            }
            return;
        }
        case Op::Spawn: u(in.b, static_cast<uint32_t>(mi_.funcs[static_cast<size_t>(in.imm)].params.size())); d(in.a); return;
        case Op::StartNative: u(in.b, static_cast<uint32_t>(mi_.natives[static_cast<size_t>(in.imm)].args.size())); d(in.a); return;
        case Op::AwaitTime: case Op::AwaitFrames: case Op::AwaitTask: u(in.b); resume(in.c); return;
        case Op::AwaitCall: u(in.b, static_cast<uint32_t>(mi_.funcs[static_cast<size_t>(in.imm)].params.size())); resume(in.c); return;
        case Op::AwaitAny: u(in.b, static_cast<uint32_t>(in.imm)); resume(in.c); return;
        case Op::CancelAll: u(in.a, in.b); u(in.c); return;
        default: break;
    }
    Ty k;
    if (InFamily(in.op, Op::Neg_I8, k) || InFamily(in.op, Op::BNot_I8, k) || InFamily(in.op, Op::AddK_I8, k) || InFamily(in.op, Op::MulK_I8, k) ||
        InFamily(in.op, Op::DivK_I8, k) || InFamily(in.op, Op::ModK_I8, k)) { u(in.b); d(in.a); return; }
    if (InFamily(in.op, Op::IncJLt_I8, k)) { u(in.a); u(in.b); d(in.a); return; }
    if (InFamily(in.op, Op::JEq_I8, k) || InFamily(in.op, Op::JNe_I8, k) || InFamily(in.op, Op::JLt_I8, k) || InFamily(in.op, Op::JLe_I8, k) ||
        InFamily(in.op, Op::JNLt_I8, k) || InFamily(in.op, Op::JNLe_I8, k)) { u(in.a); u(in.b); return; }
    u(in.b); u(in.c); d(in.a);   // Add, Sub, Mul, Div, Mod, Shl, Shr, Eq, Ne, Lt, Le
}

// ---------------------------------------------------------------------------------------------------------------------
// Memory regions: registers that are indexed at run time
// ---------------------------------------------------------------------------------------------------------------------
// The largest value `reg` can have before `node`, from the definitions in the same block: an element offset is a sum of IdxMul results (each
// range-checked) and constants. `stride`: the step between possible values when there is a single index, else 1.
bool Flow::Offset(size_t node, uint32_t reg, uint64_t& max, uint64_t& stride, int depth) const {
    if (depth > 8) return false;
    std::vector<Rng> use, def;
    for (size_t i = node; i > 0;) {
        if (leader_[i]) return false;
        --i;
        const Node& n = nodes[i];
        Effects(n, use, def);
        bool hit = false;
        for (const Rng& r : def) if (reg >= r.reg && reg < r.reg + r.n) hit = true;
        if (!hit) continue;
        const Op op = static_cast<Op>(n.in.op);
        Ty k;
        if (op == Op::IdxMul) { max = (static_cast<uint64_t>(static_cast<uint32_t>(n.in.imm)) - 1) * n.in.c; stride = std::max<uint64_t>(n.in.c, 1); return true; }
        if (op == Op::Mov) return Offset(i, n.in.b, max, stride, depth + 1);
        if (op == Op::LoadI) { max = static_cast<uint64_t>(static_cast<int64_t>(n.in.imm)); stride = std::max<uint64_t>(max, 1); return n.in.imm >= 0; }
        if (InFamily(n.in.op, Op::AddK_I8, k)) {
            if (n.in.imm < 0 || !Offset(i, n.in.b, max, stride, depth + 1)) return false;
            max += static_cast<uint64_t>(n.in.imm);
            stride = 1;
            return true;
        }
        if (InFamily(n.in.op, Op::Add_I8, k) && !IsFloat(k)) {
            uint64_t m2 = 0, s2 = 1;
            if (!Offset(i, n.in.b, max, stride, depth + 1) || !Offset(i, n.in.c, m2, s2, depth + 1)) return false;
            max += m2;
            stride = 1;
            return true;
        }
        return false;
    }
    return false;
}

void Flow::FindRegions() {
    std::vector<char> mem(fi_.numRegs, 0);
    spans_.assign(nodes.size(), Span());
    for (size_t i = 0; i < nodes.size(); ++i) {
        const Instr& in = nodes[i].in;
        const Op op = static_cast<Op>(in.op);
        Span s;
        if (op == Op::LdRA || op == Op::StRA) {
            s.first = in.b + (static_cast<uint32_t>(in.imm) >> 16);
            s.count = static_cast<uint32_t>(in.imm) & 0xFFFFu;
        } else if (op == Op::LdIdx || op == Op::StIdx) {
            uint64_t max = 0, stride = 1;
            s.first = in.b + static_cast<uint32_t>(in.imm);
            if (s.first < fi_.numRegs && Offset(i, in.c, max, stride, 0) && s.first + max < fi_.numRegs) {
                s.step = static_cast<uint32_t>(stride);
                s.count = static_cast<uint32_t>(max / stride) + 1;
                s.checked = true;
            } else {
                s.count = s.first < fi_.numRegs ? fi_.numRegs - s.first : 0;   // unknown offset: anything from the base on
            }
        } else if (op == Op::LdGIdx || op == Op::StGIdx) {
            uint64_t max = 0, stride = 1;
            s.first = static_cast<uint32_t>(in.imm);
            if (Offset(i, in.c, max, stride, 0) && s.first + max < m_.numGlobalSlots) { s.step = static_cast<uint32_t>(stride); s.count = static_cast<uint32_t>(max / stride) + 1; s.checked = true; }
            spans_[i] = s;
            continue;
        } else {
            continue;
        }
        spans_[i] = s;
        const uint32_t end = std::min<uint32_t>(fi_.numRegs, s.first + (s.count ? (s.count - 1) * s.step + 1 : 0));
        for (uint32_t r = s.first; r < end; ++r) mem[r] = 1;
    }
    regionOf.assign(fi_.numRegs, -1);
    memTy.assign(fi_.numRegs, Ty::None);
    for (uint32_t r = 0; r < fi_.numRegs; ++r) {
        if (!mem[r]) continue;
        if (r == 0 || !mem[r - 1]) { Region g; g.first = r; regions.push_back(g); }
        regionOf[r] = static_cast<int32_t>(regions.size()) - 1;
        ++regions.back().count;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Control flow and webs
// ---------------------------------------------------------------------------------------------------------------------
void Flow::BuildBlocks() {
    blockAt.assign(fi_.codeEnd - fi_.codeStart, -1);
    std::vector<int32_t> blockOfNode(nodes.size() + 1, -1);
    for (uint32_t i = 0; i < nodes.size(); ++i) {
        if (leader_[i]) {
            blockOfNode[i] = static_cast<int32_t>(blocks.size());
            blockAt[nodes[i].pc - fi_.codeStart] = blockOfNode[i];
            blocks.emplace_back();
            blocks.back().first = i;
        }
        blocks.back().last = i + 1;
    }
    for (size_t b = 0; b < blocks.size(); ++b) {
        const Node& n = nodes[blocks[b].last - 1];
        const Op op = static_cast<Op>(n.in.op);
        if (IsJump(n.in.op)) blocks[b].succ.push_back(static_cast<uint32_t>(blockOfNode[nodeAt_[static_cast<uint32_t>(n.in.imm) - fi_.codeStart]]));
        if (!IsTerminator(op) && b + 1 < blocks.size()) {
            const uint32_t next = static_cast<uint32_t>(b) + 1;
            if (blocks[b].succ.empty() || blocks[b].succ[0] != next) blocks[b].succ.push_back(next);
            blocks[b].falls = !IsAwait(op);
        }
    }
    for (size_t b = 0; b < blocks.size(); ++b) for (const uint32_t s : blocks[b].succ) blocks[s].pred.push_back(static_cast<uint32_t>(b));
    for (size_t r = 0; r < fi_.resumes.size(); ++r) {
        const int32_t b = blockAt[fi_.resumes[r].pc - fi_.codeStart];
        if (b >= 0) blocks[static_cast<size_t>(b)].resume = static_cast<int32_t>(r);
    }
    std::vector<Rng> use, def;
    for (Node& n : nodes) {
        Effects(n, use, def);
        for (const Rng& r : use) for (uint32_t k = 0; k < r.n; ++k) n.use.push_back({r.reg + k, -1});
        for (const Rng& r : def) for (uint32_t k = 0; k < r.n; ++k) n.def.push_back({r.reg + k, -1});
    }
}

void Flow::BuildWebs() {
    const size_t nb = blocks.size(), nr = fi_.numRegs;
    // liveness of registers (those in regions excluded)
    std::vector<BitSet> use(nb, BitSet(nr)), def(nb, BitSet(nr)), in(nb, BitSet(nr));
    for (size_t b = 0; b < nb; ++b)
        for (uint32_t i = blocks[b].first; i < blocks[b].last; ++i) {
            for (const Opnd& o : nodes[i].use) if (regionOf[o.reg] < 0 && !def[b].Test(o.reg)) use[b].Set(o.reg);
            for (const Opnd& o : nodes[i].def) if (regionOf[o.reg] < 0) def[b].Set(o.reg);
        }
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t b = nb; b-- > 0;) {
            BitSet out(nr);
            for (const uint32_t s : blocks[b].succ) out.Or(in[s]);
            if (in[b].Transfer(use[b], out, def[b])) changed = true;
        }
    }
    // Every definition, and every register live into a block, is a point; points that can be the same value are united.
    std::vector<int32_t> parent;
    std::vector<uint32_t> regOfPoint;
    auto point = [&](uint32_t reg) { parent.push_back(static_cast<int32_t>(parent.size())); regOfPoint.push_back(reg); return static_cast<int32_t>(parent.size()) - 1; };
    std::function<int32_t(int32_t)> find = [&](int32_t x) { while (parent[static_cast<size_t>(x)] != x) { int32_t& p = parent[static_cast<size_t>(x)]; p = parent[static_cast<size_t>(p)]; x = p; } return x; };
    auto unite = [&](int32_t a, int32_t b) { a = find(a); b = find(b); if (a != b) parent[static_cast<size_t>(std::max(a, b))] = std::min(a, b); };
    std::vector<std::vector<std::pair<uint32_t, int32_t>>> entry(nb);
    std::vector<int32_t> cur(nr, -1);
    const size_t np = fi_.params.size();
    std::vector<int32_t> paramPoint(np, -1);
    std::vector<char> undefined;   // per point: the register is read before any write on some path
    for (size_t r = 0; r < np; ++r) if (regionOf[r] < 0) paramPoint[r] = point(static_cast<uint32_t>(r));
    for (size_t b = 0; b < nb; ++b) in[b].Each([&](uint32_t r) { entry[b].emplace_back(r, point(r)); });
    std::vector<int32_t> initPoints;
    for (const auto& e : entry[0]) {
        if (e.first < np) unite(e.second, paramPoint[e.first]); else initPoints.push_back(e.second);
    }
    for (size_t b = 0; b < nb; ++b) {
        std::vector<uint32_t> touched;
        for (const auto& e : entry[b]) { cur[e.first] = e.second; touched.push_back(e.first); }
        for (uint32_t i = blocks[b].first; i < blocks[b].last; ++i) {
            for (Opnd& o : nodes[i].use) if (regionOf[o.reg] < 0) o.web = cur[o.reg];
            for (Opnd& o : nodes[i].def) if (regionOf[o.reg] < 0) { o.web = cur[o.reg] = point(o.reg); touched.push_back(o.reg); }
        }
        for (const uint32_t s : blocks[b].succ) for (const auto& e : entry[s]) unite(cur[e.first], e.second);
        for (const uint32_t r : touched) cur[r] = -1;
    }
    // points -> webs
    std::vector<int32_t> webOf(parent.size(), -1);
    auto web = [&](int32_t p) {
        int32_t& w = webOf[static_cast<size_t>(find(p))];
        if (w < 0) { w = static_cast<int32_t>(webs.size()); webs.emplace_back(); webs.back().reg = regOfPoint[static_cast<size_t>(p)]; }
        return w;
    };
    paramWeb.assign(np, -1);
    for (size_t r = 0; r < np; ++r) {
        bool used = false;
        if (paramPoint[r] < 0) continue;
        for (const auto& e : entry[0]) if (e.first == r) used = true;
        if (!used) continue;
        paramWeb[r] = web(paramPoint[r]);
        Web& w = webs[static_cast<size_t>(paramWeb[r])];
        w.param = true;
    }
    for (Node& n : nodes) {
        for (Opnd& o : n.use) if (o.web >= 0) o.web = web(o.web);
        for (Opnd& o : n.def) if (o.web >= 0) o.web = web(o.web);
    }
    for (const int32_t p : initPoints) webs[static_cast<size_t>(web(p))].init = true;
    for (size_t b = 0; b < nb; ++b) for (const auto& e : entry[b]) blocks[b].liveIn.push_back(web(e.second));
    for (Block& b : blocks) {
        for (const uint32_t s : b.succ) for (const int32_t w : blocks[s].liveIn) b.liveOut.push_back(w);
        std::sort(b.liveOut.begin(), b.liveOut.end());
        b.liveOut.erase(std::unique(b.liveOut.begin(), b.liveOut.end()), b.liveOut.end());
    }
    for (Node& n : nodes) {
        if (!IsAwait(static_cast<Op>(n.in.op))) continue;
        for (const Opnd& o : n.use) if (o.web >= 0) n.save.push_back(o.web);
    }
    for (Block& b : blocks) {   // an await: what the code after it reads has to be in the frame, except the result that arrives there
        Node& n = nodes[b.last - 1];
        if (!IsAwait(static_cast<Op>(n.in.op))) continue;
        for (const int32_t w : b.liveOut) {
            bool isResult = false;
            for (const Opnd& o : n.def) if (o.web == w) isResult = true;
            if (!isResult) n.save.push_back(w);
        }
        std::sort(n.save.begin(), n.save.end());
        n.save.erase(std::unique(n.save.begin(), n.save.end()), n.save.end());
    }
    std::vector<uint32_t> count(nr, 0);
    for (Web& w : webs) {
        const uint32_t k = ++count[w.reg];
        w.name = "r" + std::to_string(w.reg) + (k > 1 ? "_" + std::to_string(k) : std::string());
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Types
// ---------------------------------------------------------------------------------------------------------------------
TypeId Flow::ElemType(const Opnd& array) const {
    const TypeId t = OpndType(array);
    return t == 0 || t == kMixed || m_.types.Get(t).kind != TypeKind::DynArray ? 0 : m_.types.Get(t).elem;
}

void Flow::InferTypes() {
    const TypeTable& types = m_.types;
    for (size_t r = 0; r < paramWeb.size(); ++r) {
        const Leaf& l = self_.params[r];
        if (paramWeb[r] >= 0) { webs[static_cast<size_t>(paramWeb[r])].ty = l.ty; webs[static_cast<size_t>(paramWeb[r])].type = l.type; }
        else if (regionOf[r] >= 0) memTy[r] = l.ty;
    }
    bool changed = true;
    // The code generator drops a conversion that keeps the slot (uint8 -> int64), so a variable of the script can have narrower definitions than its
    // declaration says. What else reaches it must fit as well: the constants (misfit: the types that one of them does not fit in) ...
    std::vector<uint32_t> misfit(webs.size(), 0), misfitMem(fi_.numRegs, 0);
    auto misfits = [&](const Opnd& o) -> uint32_t& { return o.web >= 0 ? misfit[static_cast<size_t>(o.web)] : misfitMem[o.reg]; };
    auto setTy = [&](const Opnd& o, Ty ty, TypeId type = 0) {
        if (o.web >= 0) {
            Web& w = webs[static_cast<size_t>(o.web)];
            Ty t = JoinTy(w.ty, ty);
            if (misfit[static_cast<size_t>(o.web)] & TyBit(t)) t = Ty::Raw;
            const TypeId s = JoinType(w.type, type);
            if (t != w.ty || s != w.type) { w.ty = t; w.type = s; changed = true; }
        } else {
            Ty t = JoinTy(memTy[o.reg], ty);
            if (misfitMem[o.reg] & TyBit(t)) t = Ty::Raw;
            if (t != memTy[o.reg]) { memTy[o.reg] = t; changed = true; }
        }
    };
    auto addMisfits = [&](const Opnd& o, uint32_t set) {
        uint32_t& m = misfits(o);
        if ((m | set) == m) return;
        m |= set;
        changed = true;
        setTy(o, Ty::None);
    };
    auto elemLeaves = [&](const Opnd& array) -> std::vector<Leaf> {   // the element layout of an array operand, empty when unknown
        const TypeId t = ElemType(array);
        return t ? SlotLeaves(types, t) : std::vector<Leaf>();
    };
    auto madeHere = [&](const Opnd& array, int32_t imm) {   // the operations that create arrays say what is in them
        const TypeId elem = ::rscript::detail::ArrElemType(imm);
        if (elem != 0 && elem < mi_.arrayOf.size() && OpndType(array) == 0) setTy(array, Ty::Ref, mi_.arrayOf[elem]);
    };
    auto leafAt = [](const std::vector<Leaf>& l, uint32_t i) { return i < l.size() ? l[i] : Leaf(); };
    // ... and the values of unknown type (not constants), which could be anything, also a handle.
    std::vector<char> unknownLoad(webs.size(), 0), unknownMem(fi_.numRegs, 0);
    auto markUnknown = [&](const Opnd& o) {
        char& u = o.web >= 0 ? unknownLoad[static_cast<size_t>(o.web)] : unknownMem[o.reg];
        if (!u) { u = 1; changed = true; }
    };
    auto isUnknown = [&](const Opnd& o) { return o.web >= 0 ? unknownLoad[static_cast<size_t>(o.web)] != 0 : unknownMem[o.reg] != 0; };
    auto forward = [&] {   // what the definitions say
        for (size_t i = 0; i < nodes.size(); ++i) {
            const Node& n = nodes[i];
            const Instr& in = n.in;
            const Op op = static_cast<Op>(in.op);
            auto set = [&](size_t k, Ty ty, TypeId type = 0) {
                if (k >= n.def.size()) return;
                if (ty == Ty::None) markUnknown(n.def[k]); else setTy(n.def[k], ty, type);
            };
            auto setLeaf = [&](size_t k, const Leaf& l) { set(k, l.ty, l.type); };
            Ty k;
            switch (op) {
                case Op::Mov: {
                    const Ty t = OpndTy(n.use[0]);
                    addMisfits(n.def[0], misfits(n.use[0]));
                    if (t != Ty::None) setTy(n.def[0], t, OpndType(n.use[0]));
                    else if (isUnknown(n.use[0])) markUnknown(n.def[0]);
                    continue;
                }
                case Op::LoadI: addMisfits(n.def[0], Misfits(static_cast<uint64_t>(static_cast<int64_t>(in.imm)))); continue;
                case Op::LoadK: addMisfits(n.def[0], Misfits(m_.constants[static_cast<size_t>(in.imm)])); continue;
                case Op::ArrFree: continue;   // writes 0, which fits every type
                case Op::LoadStr: setTy(n.def[0], Ty::Raw, tid::String); continue;
                case Op::LoadG: setLeaf(0, mi_.globals[static_cast<size_t>(in.imm)]); continue;
                case Op::LdGA: setLeaf(0, leafAt(mi_.globals, static_cast<uint32_t>(in.imm))); continue;
                case Op::LdGIdx: setLeaf(0, leafAt(mi_.globals, static_cast<uint32_t>(in.imm))); continue;
                case Op::LoadX: { const TypeId t = m_.externs[static_cast<size_t>(in.imm)].type; set(0, TyOf(types, t), t); continue; }
                case Op::LdRA: case Op::LdIdx: {
                    const Span& s = spans_[i];
                    Ty t = Ty::None;
                    bool unknown = false;
                    for (uint32_t j = 0; j < s.count; ++j) { const uint32_t r = s.first + j * s.step; t = JoinTy(t, memTy[r]); unknown = unknown || unknownMem[r]; addMisfits(n.def[0], misfitMem[r]); }
                    if (t != Ty::None) set(0, t); else if (unknown) markUnknown(n.def[0]);
                    continue;
                }
                case Op::StRA: case Op::StIdx: {
                    const Span& s = spans_[i];
                    const Ty t = OpndTy(n.use[0]);
                    const bool unknown = t == Ty::None && isUnknown(n.use[0]);
                    for (uint32_t j = 0; j < s.count; ++j) { const Opnd o{s.first + j * s.step, -1}; addMisfits(o, misfits(n.use[0])); if (unknown) markUnknown(o); else setTy(o, t); }
                    continue;
                }
                case Op::Cvt: set(0, static_cast<Ty>(static_cast<uint32_t>(in.imm) & 0xFFu)); continue;
                case Op::Not: case Op::EqStr: case Op::NeStr: set(0, Ty::Bool); continue;
                case Op::BAnd: case Op::BOr: case Op::BXor: case Op::BAndK: case Op::BOrK: case Op::BXorK: {   // numbers, never handles
                    const bool k = n.use.size() == 1;
                    const Ty x = OpndTy(n.use[0]), y = k ? Ty::None : OpndTy(n.use[1]);
                    const uint32_t mx = misfits(n.use[0]), my = k ? Misfits(static_cast<uint64_t>(static_cast<int64_t>(in.imm))) : misfits(n.use[1]);
                    const bool masked = (op == Op::BAnd || op == Op::BAndK) && (x == Ty::Bool || y == Ty::Bool || (IsInt(x) && !IsSigned(x)) || (IsInt(y) && !IsSigned(y)));
                    if (!masked) addMisfits(n.def[0], mx | my);   // `and` with an unsigned value: the result is not larger than that value
                    if (!k && ((x == Ty::None && isUnknown(n.use[0])) || (y == Ty::None && isUnknown(n.use[1])))) { if (x != Ty::None || y != Ty::None) setTy(n.def[0], Ty::Raw); }
                    else setTy(n.def[0], JoinTy(x, y));
                    continue;
                }
                case Op::FAddK: case Op::FSubK: case Op::FMulK: case Op::FDivK: set(0, Ty::F32); continue;
                case Op::Concat: case Op::ConcatN: set(0, Ty::Ref, tid::String); continue;
                case Op::Call: { const FuncSig& f = mi_.funcs[static_cast<size_t>(in.imm)]; for (size_t j = 0; j < f.rets.size(); ++j) setLeaf(j, f.rets[j]); continue; }
                case Op::CallN: { const NativeSig& f = mi_.natives[static_cast<size_t>(in.imm)]; for (size_t j = 0; j < f.rets.size(); ++j) setLeaf(j, f.rets[j]); continue; }
                case Op::IdxMul: case Op::ArrOff: case Op::SpanIdx: case Op::ArrLen: set(0, Ty::U64); continue;
                case Op::ArrGet: setLeaf(0, leafAt(elemLeaves(n.use[0]), 0)); continue;
                case Op::ArrLd: setLeaf(0, leafAt(elemLeaves(n.use[0]), static_cast<uint32_t>(in.imm))); continue;
                case Op::ArrLdF: setLeaf(0, leafAt(elemLeaves(n.use[0]), static_cast<uint32_t>(in.imm) & 0xFFFFu)); continue;
                case Op::ArrLdN: { const auto l = elemLeaves(n.use[0]); for (size_t j = 0; j < n.def.size(); ++j) setLeaf(j, leafAt(l, static_cast<uint32_t>(j))); continue; }
                case Op::ArrAdd: case Op::ArrResize: madeHere(n.use[0], in.imm); set(0, Ty::Ref, OpndType(n.use[0])); continue;
                case Op::ArrReserve: madeHere(n.use[0], in.imm); continue;
                case Op::ArrCopy: set(0, Ty::Ref, OpndType(n.use[0])); continue;
                case Op::ArrAlgo: {
                    using namespace ::rscript::detail;
                    const uint32_t sub = in.c & 0xFFu, kind = in.c >> 8;
                    madeHere(n.use[0], in.imm);
                    const auto l = elemLeaves(n.use[0]);
                    switch (sub) {
                        case kAlgoInsert: case kAlgoAddRange: case kAlgoMapSet: set(0, Ty::Ref, OpndType(n.use[0])); break;
                        case kAlgoIndexOf: case kAlgoMapGet: set(0, Ty::I64); break;
                        case kAlgoContains: case kAlgoRemove: case kAlgoMapRemove: case kAlgoMapHas: set(0, Ty::Bool); break;
                        case kAlgoSum: set(0, kind == kKindF32 ? Ty::F32 : kind == kKindF64 ? Ty::F64 : kind == kKindSigned ? Ty::I64 : Ty::U64); break;
                        case kAlgoMin: case kAlgoMax: setLeaf(0, leafAt(l, 0)); break;
                        case kAlgoMapTryGet: set(0, Ty::Bool); for (size_t j = 1; j < n.def.size(); ++j) setLeaf(j, leafAt(l, static_cast<uint32_t>(j))); break;
                        default: break;
                    }
                    continue;
                }
                case Op::SpanSlice: set(0, Ty::Ref, OpndType(n.use[0])); set(1, Ty::U64); set(2, Ty::U64); continue;
                case Op::Spawn: case Op::StartNative: set(0, Ty::Raw); continue;
                case Op::AwaitTime: case Op::AwaitFrames: case Op::AwaitTask: case Op::AwaitCall: case Op::AwaitAny: {
                    const auto l = SlotLeaves(types, fi_.resumes[in.c].resultType);
                    for (size_t j = 0; j < n.def.size(); ++j) setLeaf(j, leafAt(l, static_cast<uint32_t>(j)));
                    continue;
                }
                default: break;
            }
            if (n.def.empty()) continue;
            if (InFamily(in.op, Op::Eq_I8, k) || InFamily(in.op, Op::Ne_I8, k) || InFamily(in.op, Op::Lt_I8, k) || InFamily(in.op, Op::Le_I8, k)) { set(0, Ty::Bool); continue; }
            static const Op kFamilies[] = {Op::Add_I8, Op::Sub_I8, Op::Mul_I8, Op::Div_I8, Op::Mod_I8, Op::Neg_I8, Op::BNot_I8, Op::Shl_I8, Op::Shr_I8, Op::AddK_I8, Op::MulK_I8,
                                           Op::DivK_I8, Op::ModK_I8, Op::IncJLt_I8};
            for (const Op f : kFamilies) if (InFamily(in.op, f, k)) { set(0, k); break; }
        }
    };
    for (;;) {   // ends: types only ever get wider, marks and misfits only ever get more
        while (changed) { changed = false; forward(); }
        // A type that was not known yet in an early round left its mark: collect the marks again, now that the types are settled.
        std::fill(unknownLoad.begin(), unknownLoad.end(), 0);
        std::fill(unknownMem.begin(), unknownMem.end(), 0);
        do { changed = false; forward(); } while (changed);
        for (size_t w = 0; w < webs.size(); ++w) if (unknownLoad[w] && Narrow(webs[w].ty)) { webs[w].ty = Ty::Ref; changed = true; }
        for (uint32_t r = 0; r < fi_.numRegs; ++r) if (unknownMem[r] && Narrow(memTy[r])) { memTy[r] = Ty::Ref; changed = true; }
        if (!changed) break;
    }
    // Values no definition describes (constants, elements of arrays of unknown type): the uses decide. A value used in two ways keeps its bits.
    std::vector<Ty> want(webs.size(), Ty::None), weak(webs.size(), Ty::None);
    for (int round = 0; round < 8; ++round) {
        bool again = false;
        auto hint = [&](const Opnd& o, Ty ty, bool isWeak = false) {
            if (o.web < 0 || ty == Ty::None || webs[static_cast<size_t>(o.web)].ty != Ty::None) return;
            Ty& t = isWeak ? weak[static_cast<size_t>(o.web)] : want[static_cast<size_t>(o.web)];
            const Ty j = JoinTy(t, ty);
            if (j != t) { t = j; again = true; }
        };
        auto known = [&](const Opnd& o) {
            const Ty t = OpndTy(o);
            return t != Ty::None || o.web < 0 ? t : want[static_cast<size_t>(o.web)];
        };
        for (size_t i = nodes.size(); i-- > 0;) {
            const Node& n = nodes[i];
            const Instr& in = n.in;
            const Op op = static_cast<Op>(in.op);
            Ty k;
            switch (op) {
                case Op::Mov: hint(n.use[0], known(n.def[0])); hint(n.def[0], known(n.use[0])); continue;
                case Op::JmpF: case Op::JmpT: case Op::Not: hint(n.use[0], Ty::Bool); continue;
                case Op::BAnd: case Op::BOr: case Op::BXor: case Op::BAndK: case Op::BOrK: case Op::BXorK: {
                    // the other operand says what a constant is for; a value of unknown type may be wider than it
                    auto bits = [&](const Opnd& o, Ty ty) { hint(o, Narrow(ty) && isUnknown(o) ? Ty::I64 : ty); };
                    bits(n.use[0], known(n.def[0]));
                    if (n.use.size() == 1) { bits(n.def[0], known(n.use[0])); continue; }
                    bits(n.use[1], known(n.def[0]));
                    bits(n.use[0], known(n.use[1]));
                    bits(n.use[1], known(n.use[0]));
                    continue;
                }
                case Op::StoreG: hint(n.use[0], mi_.globals[static_cast<size_t>(in.imm)].ty); continue;
                case Op::StGA: case Op::StGIdx: hint(n.use[0], leafAt(mi_.globals, static_cast<uint32_t>(in.imm)).ty); hint(n.use[1], Ty::I64, true); continue;
                case Op::LdGA: case Op::LdGIdx: case Op::LdRA: case Op::LdIdx: hint(n.use[0], Ty::I64, true); continue;
                case Op::StRA: case Op::StIdx: { const Span& s = spans_[i]; if (s.count) hint(n.use[0], memTy[s.first]); hint(n.use[1], Ty::I64, true); continue; }
                case Op::JLtKS: case Op::JLeKS: case Op::JGtKS: case Op::JGeKS: hint(n.use[0], Ty::I64, true); continue;
                case Op::JLtKU: case Op::JLeKU: case Op::JGtKU: case Op::JGeKU: hint(n.use[0], Ty::U64, true); continue;
                case Op::FJLtK: case Op::FJLeK: case Op::FJGtK: case Op::FJGeK: case Op::FJNLtK: case Op::FJNLeK: case Op::FJNGtK: case Op::FJNGeK:
                case Op::FAddK: case Op::FSubK: case Op::FMulK: case Op::FDivK: hint(n.use[0], Ty::F32); continue;
                case Op::Cvt: hint(n.use[0], static_cast<Ty>(static_cast<uint32_t>(in.imm) >> 8)); continue;
                case Op::Call: { const FuncSig& f = mi_.funcs[static_cast<size_t>(in.imm)]; for (size_t j = 0; j < n.use.size(); ++j) hint(n.use[j], f.params[j].ty); continue; }
                case Op::CallN: { const NativeSig& f = mi_.natives[static_cast<size_t>(in.imm)]; for (size_t j = 0; j < n.use.size(); ++j) hint(n.use[j], f.args[j].ty); continue; }
                case Op::Ret: case Op::RetN: for (size_t j = 0; j < n.use.size() && j < self_.rets.size(); ++j) hint(n.use[j], self_.rets[j].ty); continue;
                case Op::ArrPut: hint(n.use[0], leafAt(elemLeaves(n.use[1]), 0).ty); hint(n.use[2], Ty::I64, true); hint(n.use[1], Ty::Ref); continue;
                case Op::ArrStF: hint(n.use[0], leafAt(elemLeaves(n.use[1]), static_cast<uint32_t>(in.imm) & 0xFFFFu).ty); hint(n.use[2], Ty::I64, true); hint(n.use[1], Ty::Ref); continue;
                case Op::ArrStN: { const auto l = elemLeaves(n.use[static_cast<size_t>(in.imm)]); for (size_t j = 0; j < static_cast<size_t>(in.imm); ++j) hint(n.use[j], leafAt(l, static_cast<uint32_t>(j)).ty); continue; }
                case Op::ArrAdd: { const auto l = elemLeaves(n.use[0]); for (size_t j = 1; j < n.use.size(); ++j) hint(n.use[j], leafAt(l, static_cast<uint32_t>(j - 1)).ty); hint(n.use[0], Ty::Ref); continue; }
                case Op::ArrGet: case Op::ArrLdF: case Op::ArrLdN: case Op::ArrOff: case Op::ArrLd: hint(n.use[0], Ty::Ref); hint(n.use[1], Ty::I64, true); continue;
                case Op::ArrLen: case Op::ArrCopy: case Op::ArrFree: case Op::ArrClear: hint(n.use[0], Ty::Ref); continue;
                case Op::ArrResize: case Op::ArrReserve: case Op::ArrRemove: hint(n.use[0], Ty::Ref); hint(n.use[1], Ty::I64, true); continue;
                case Op::IdxMul: hint(n.use[0], Ty::I64, true); continue;
                case Op::AwaitTime: hint(n.use[0], Ty::F64); continue;
                default: break;
            }
            static const Op kSame[] = {Op::Add_I8, Op::Sub_I8, Op::Mul_I8, Op::Div_I8, Op::Mod_I8, Op::Neg_I8, Op::BNot_I8, Op::AddK_I8, Op::MulK_I8, Op::DivK_I8, Op::ModK_I8, Op::IncJLt_I8,
                                       Op::Eq_I8, Op::Ne_I8, Op::Lt_I8, Op::Le_I8, Op::JEq_I8, Op::JNe_I8, Op::JLt_I8, Op::JLe_I8, Op::JNLt_I8, Op::JNLe_I8};
            for (const Op f : kSame) if (InFamily(in.op, f, k)) { for (const Opnd& o : n.use) hint(o, k); break; }
            if (InFamily(in.op, Op::Shl_I8, k) || InFamily(in.op, Op::Shr_I8, k)) { hint(n.use[0], k); hint(n.use[1], Ty::I64, true); }
        }
        if (!again) break;
    }
    for (size_t w = 0; w < webs.size(); ++w) {
        if (webs[w].ty != Ty::None) continue;
        webs[w].ty = want[w] != Ty::None ? want[w] : weak[w] != Ty::None ? weak[w] : unknownLoad[w] ? Ty::Ref : Ty::Raw;
        if (webs[w].ty == Ty::Raw && unknownLoad[w]) webs[w].ty = Ty::Ref;
        if (misfit[w] & TyBit(webs[w].ty)) webs[w].ty = Ty::Raw;
    }
    for (Region& g : regions) {
        Ty t = Ty::None;
        bool uniform = true, refs = false;
        for (uint32_t r = g.first; r < g.first + g.count; ++r) {
            if (memTy[r] == Ty::Ref || (memTy[r] == Ty::None && unknownMem[r])) refs = true;
            if (t != Ty::None && memTy[r] != t) uniform = false;
            if (memTy[r] != Ty::None) t = memTy[r];
        }
        for (uint32_t r = g.first; r < g.first + g.count; ++r) if (misfitMem[r] & TyBit(t)) uniform = false;
        g.onStack = refs || g.count > kMaxCppArray || fi_.IsCoroutine();
        g.ty = !g.onStack && uniform && t != Ty::Raw ? t : Ty::None;
        if (g.onStack) needsFrame = true;
    }
    returned.assign(self_.rets.size(), Ty::None);
    for (const Node& n : nodes) {
        const Op op = static_cast<Op>(n.in.op);
        if (op == Op::Ret || op == Op::RetN) for (size_t j = 0; j < n.use.size() && j < returned.size(); ++j) returned[j] = JoinTy(returned[j], OpndTy(n.use[j]));
    }
}

// `"HP " + ToString(hp)`: a ToString result that only goes into one concatenation of the same block is never made a script string. Its variable
// holds the number, and the concatenation writes the digits.
void Flow::FuseText() {
    std::vector<uint32_t> defs(webs.size(), 0), uses(webs.size(), 0);
    for (size_t r = 0; r < paramWeb.size(); ++r) if (paramWeb[r] >= 0) ++defs[static_cast<size_t>(paramWeb[r])];
    for (const Node& n : nodes) {
        for (const Opnd& o : n.def) if (o.web >= 0) ++defs[static_cast<size_t>(o.web)];
        for (const Opnd& o : n.use) if (o.web >= 0) ++uses[static_cast<size_t>(o.web)];
    }
    for (const Block& b : blocks)
        for (uint32_t i = b.first; i < b.last; ++i) {
            const Node& n = nodes[i];
            if (static_cast<Op>(n.in.op) != Op::CallN || !mi_.natives[static_cast<size_t>(n.in.imm)].toString || n.def[0].web < 0) continue;
            Web& w = webs[static_cast<size_t>(n.def[0].web)];
            if (defs[static_cast<size_t>(n.def[0].web)] != 1 || uses[static_cast<size_t>(n.def[0].web)] != 1 || w.init) continue;
            for (uint32_t j = i + 1; j < b.last; ++j) {
                if (!nodes[j].UseOf(w.reg) || nodes[j].UseOf(w.reg)->web != n.def[0].web) continue;
                const Op op = static_cast<Op>(nodes[j].in.op);
                if (op == Op::Concat || op == Op::ConcatN) {
                    const Ty t = mi_.natives[static_cast<size_t>(n.in.imm)].args[0].ty;
                    w.ty = IsSigned(t) ? Ty::I64 : IsInt(t) ? Ty::U64 : IsFloat(t) ? Ty::F64 : Ty::Bool;
                    w.type = 0;
                    w.text = true;
                }
                break;
            }
        }
}

// ---------------------------------------------------------------------------------------------------------------------
// What an operation may do behind the function's back
// ---------------------------------------------------------------------------------------------------------------------
bool ModuleInfo::MayCollect(const Instr& in) const {
    switch (static_cast<Op>(in.op)) {
        case Op::Concat: case Op::ConcatN: case Op::ArrCopy: case Op::ArrAdd: case Op::ArrResize: case Op::ArrAlgo: case Op::LoadX: case Op::StoreX: case Op::Spawn:
        case Op::StartNative: case Op::CancelAll: case Op::AwaitTime: case Op::AwaitFrames: case Op::AwaitTask: case Op::AwaitCall: case Op::AwaitAny: return true;
        case Op::CallN: return natives[static_cast<size_t>(in.imm)].collects;
        case Op::Call: return funcs[static_cast<size_t>(in.imm)].collects;
        default: return false;
    }
}
bool ModuleInfo::MayMutate(const Instr& in) const {   // array buffers, or which array a global holds
    switch (static_cast<Op>(in.op)) {
        case Op::ArrAdd: case Op::ArrResize: case Op::ArrReserve: case Op::ArrRemove: case Op::ArrClear: case Op::ArrFree: case Op::LoadX: case Op::StoreX: case Op::StartNative:
        case Op::CancelAll: case Op::AwaitTime: case Op::AwaitFrames: case Op::AwaitTask: case Op::AwaitCall: case Op::AwaitAny: return true;
        case Op::ArrAlgo: {
            using namespace ::rscript::detail;
            const uint32_t sub = in.c & 0xFFu;
            return !(sub == kAlgoReverse || sub == kAlgoSwap || sub == kAlgoIndexOf || sub == kAlgoContains || sub == kAlgoSort || sub == kAlgoMapGet || sub == kAlgoMapHas ||
                     sub == kAlgoMapTryGet || sub == kAlgoSum || sub == kAlgoMin || sub == kAlgoMax);
        }
        case Op::StoreG: { const Ty t = globals[static_cast<size_t>(in.imm)].ty; return t == Ty::Ref || t == Ty::None; }
        case Op::StGA: case Op::StGIdx: {
            const size_t i = static_cast<size_t>(in.imm);
            return i >= globals.size() || globals[i].ty == Ty::Ref || globals[i].ty == Ty::None;
        }
        case Op::CallN: return natives[static_cast<size_t>(in.imm)].mutates;
        case Op::Call: return funcs[static_cast<size_t>(in.imm)].mutates;
        default: return false;
    }
}
bool ModuleInfo::OwnerOnly(const Instr& in) const {
    switch (static_cast<Op>(in.op)) {
        case Op::LoadG: case Op::StoreG: case Op::LdGIdx: case Op::StGIdx: case Op::LdGA: case Op::StGA: case Op::ArrOff: case Op::ArrLd: case Op::ArrSt: case Op::ArrGet: case Op::ArrPut:
        case Op::ArrLdF: case Op::ArrStF: case Op::ArrLdN: case Op::ArrStN: case Op::ArrLen: case Op::ArrCopy: case Op::ArrAdd: case Op::ArrResize: case Op::ArrReserve: case Op::ArrRemove:
        case Op::ArrAlgo: case Op::ArrClear: case Op::ArrFree: case Op::SpanFill: case Op::SpanCopy: case Op::LoadX: case Op::StoreX: case Op::Concat: case Op::ConcatN: case Op::Spawn:
        case Op::StartNative: case Op::AwaitCall: case Op::CancelAll: return true;
        case Op::CallN: return natives[static_cast<size_t>(in.imm)].owner;
        case Op::Call: return funcs[static_cast<size_t>(in.imm)].owner || !funcs[static_cast<size_t>(in.imm)].native;
        default: return false;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Views: decoded array handles
// ---------------------------------------------------------------------------------------------------------------------
namespace {
// The operand that holds the array handle of an element access, and the slots per element (0: the access counts slots).
bool ArrayAccess(const Node& n, size_t& operand, uint32_t& stride) {
    switch (static_cast<Op>(n.in.op)) {
        case Op::ArrGet: operand = 0; stride = 1; return true;
        case Op::ArrPut: operand = 1; stride = 1; return true;
        case Op::ArrLdF: operand = 0; stride = static_cast<uint32_t>(n.in.imm) >> 16; return true;
        case Op::ArrStF: operand = 1; stride = static_cast<uint32_t>(n.in.imm) >> 16; return true;
        case Op::ArrLdN: operand = 0; stride = static_cast<uint32_t>(n.in.imm); return true;
        case Op::ArrStN: operand = static_cast<size_t>(n.in.imm); stride = static_cast<uint32_t>(n.in.imm); return true;
        case Op::ArrOff: operand = 0; stride = static_cast<uint32_t>(n.in.imm); return true;
        case Op::ArrLd: operand = 0; stride = 0; return true;
        case Op::ArrSt: operand = 1; stride = 0; return true;
        default: return false;
    }
}
}  // namespace

void Flow::PlaceViews() {
    const size_t nb = blocks.size();
    // Webs that are copies of one global array slot (loaded from it, or moved from such a web): an access through them uses the view of the
    // global, while the copy is current. -2: no definition seen yet, -1: not a copy.
    std::vector<int64_t> copyOf(webs.size(), -2);
    std::vector<uint32_t> defs(webs.size(), 0);
    std::vector<int32_t> movedFrom(webs.size(), -1);
    for (size_t r = 0; r < paramWeb.size(); ++r) if (paramWeb[r] >= 0) { copyOf[static_cast<size_t>(paramWeb[r])] = -1; ++defs[static_cast<size_t>(paramWeb[r])]; }
    for (const Node& n : nodes) for (const Opnd& o : n.def) {
        if (o.web < 0) continue;
        ++defs[static_cast<size_t>(o.web)];
        if (static_cast<Op>(n.in.op) == Op::Mov) movedFrom[static_cast<size_t>(o.web)] = n.use[0].web;
    }
    for (bool changed = true; changed;) {
        changed = false;
        for (const Node& n : nodes)
            for (const Opnd& o : n.def) {
                if (o.web < 0) continue;
                int64_t& c = copyOf[static_cast<size_t>(o.web)];
                const Op op = static_cast<Op>(n.in.op);
                const int64_t from = op == Op::LoadG ? n.in.imm : op == Op::Mov && n.use[0].web >= 0 ? copyOf[static_cast<size_t>(n.use[0].web)] : -1;
                const int64_t join = from == -2 ? c : c == -2 || c == from ? from : -1;
                if (join != c) { c = join; changed = true; }
            }
    }
    // The web whose handle a web holds for its whole life: a variable that is assigned once, from a variable that is assigned once. Wherever the
    // copy is alive the root still holds the same handle, although it may not be alive itself (the emitter sets it again when a coroutine resumes).
    rootOf.resize(webs.size());
    for (size_t i = 0; i < webs.size(); ++i) {
        size_t w = i;
        for (int guard = 0; guard < 64; ++guard) {
            const int32_t from = movedFrom[w];
            if (defs[w] != 1 || webs[w].init || from < 0 || defs[static_cast<size_t>(from)] != 1 || webs[static_cast<size_t>(from)].init) break;
            w = static_cast<size_t>(from);
        }
        rootOf[i] = static_cast<int32_t>(w);
    }
    // ---- is the copy current? (forward, all paths)
    std::vector<int32_t> candidates;
    std::vector<int32_t> candidateOf(webs.size(), -1);
    for (size_t w = 0; w < webs.size(); ++w) if (copyOf[w] >= 0 && webs[w].ty == Ty::Ref) { candidateOf[w] = static_cast<int32_t>(candidates.size()); candidates.push_back(static_cast<int32_t>(w)); }
    std::vector<char> fresh;   // state while walking a block
    auto stepFresh = [&](const Node& n) {
        const Op op = static_cast<Op>(n.in.op);
        if (op == Op::StoreG) {
            for (size_t c = 0; c < candidates.size(); ++c) if (copyOf[static_cast<size_t>(candidates[c])] == n.in.imm) fresh[c] = 0;
            return;
        }
        const bool writesGlobals = op != Op::ArrAdd && op != Op::ArrResize && op != Op::ArrReserve && op != Op::ArrRemove && op != Op::ArrClear && op != Op::ArrFree && op != Op::ArrAlgo && mi_.MayMutate(n.in);
        if (writesGlobals) std::fill(fresh.begin(), fresh.end(), 0);
        if ((op == Op::LoadG || op == Op::Mov) && n.def[0].web >= 0 && candidateOf[static_cast<size_t>(n.def[0].web)] >= 0) {
            const int32_t from = op == Op::Mov ? candidateOf[static_cast<size_t>(n.use[0].web)] : -1;
            fresh[static_cast<size_t>(candidateOf[static_cast<size_t>(n.def[0].web)])] = op == Op::LoadG || (from >= 0 && fresh[static_cast<size_t>(from)]);
        }
    };
    auto dataflow = [&](size_t bits, std::vector<char>& state, auto step, auto edge) {   // in[b] = AND over predecessors (optimistic start)
        std::vector<std::vector<char>> in(nb, std::vector<char>(bits, 1)), out(nb, std::vector<char>(bits, 1));
        in[0].assign(bits, 0);
        for (bool changed = true; changed;) {
            changed = false;
            for (size_t b = 0; b < nb; ++b) {
                std::vector<char> s(bits, 1);
                if (b == 0 || blocks[b].resume >= 0) s.assign(bits, 0);
                else for (const uint32_t p : blocks[b].pred) for (size_t k = 0; k < bits; ++k) if (!out[p][k]) s[k] = 0;
                edge(b, s, out);
                in[b] = s;
                state = s;
                for (uint32_t i = blocks[b].first; i < blocks[b].last; ++i) step(nodes[i], i);
                if (state != out[b]) { out[b] = state; changed = true; }
            }
        }
        return in;
    };
    auto noEdge = [](size_t, std::vector<char>&, const std::vector<std::vector<char>>&) {};
    const auto freshIn = dataflow(candidates.size(), fresh, [&](const Node& n, uint32_t) { stepFresh(n); }, noEdge);

    // ---- which view each access uses
    auto viewIndex = [&](const ViewKey& k) {
        for (size_t i = 0; i < views.size(); ++i) if (views[i] == k) return static_cast<int32_t>(i);
        views.push_back(k);
        return static_cast<int32_t>(views.size()) - 1;
    };
    auto keyOf = [&](const Opnd& o, uint32_t stride, ViewKey& k) {
        if (o.web < 0) return false;
        const size_t w = static_cast<size_t>(o.web);
        k.stride = stride;
        k.elem = ElemType(o);
        if (k.elem == 0 || (stride != 0 && m_.types.Slots(k.elem) != stride)) return false;   // unknown elements: accessed through ElemGet / ElemSet
        k.global = candidateOf[w] >= 0 && fresh[static_cast<size_t>(candidateOf[w])];
        k.id = k.global ? static_cast<uint32_t>(copyOf[w]) : static_cast<uint32_t>(rootOf[w]);
        return true;
    };
    for (int pass = 0; pass < 2; ++pass)   // element accesses first: ArrLen joins a view that exists anyway
        for (size_t b = 0; b < nb; ++b) {
            fresh = freshIn[b];
            for (uint32_t i = blocks[b].first; i < blocks[b].last; ++i) {
                Node& n = nodes[i];
                size_t operand = 0;
                uint32_t stride = 0;
                ViewKey k;
                if (pass == 0 && ArrayAccess(n, operand, stride)) {
                    if (keyOf(n.use[operand], stride, k)) n.view = viewIndex(k);
                } else if (pass == 1 && static_cast<Op>(n.in.op) == Op::ArrLen && n.use[0].web >= 0) {
                    if (keyOf(n.use[0], 0, k)) { k.stride = m_.types.Slots(k.elem); n.view = viewIndex(k); }
                }
                stepFresh(n);
            }
        }
    if (views.empty()) return;
    auto kills = [&](const Node& n, size_t v) {
        const ViewKey& k = views[v];
        const Op op = static_cast<Op>(n.in.op);
        if (op == Op::StoreG) return k.global && static_cast<uint32_t>(n.in.imm) == k.id;
        if (mi_.MayMutate(n.in)) return true;
        if (!k.global) for (const Opnd& o : n.def) if (o.web == static_cast<int32_t>(k.id)) return true;
        return false;
    };

    // ---- natural loops, and the views to load when one is entered
    std::vector<std::vector<char>> dom(nb, std::vector<char>(nb, 1));
    const bool small = nb <= 2000;   // the simple quadratic dominator sets; a bigger function just loads its views inside the loops
    if (small) {
        dom[0].assign(nb, 0);
        dom[0][0] = 1;
        for (bool changed = true; changed;) {
            changed = false;
            for (size_t b = 1; b < nb; ++b) {
                std::vector<char> s(nb, 1);
                if (blocks[b].resume >= 0) s.assign(nb, 0);   // entered from outside as well
                else for (const uint32_t p : blocks[b].pred) for (size_t k = 0; k < nb; ++k) if (!dom[p][k]) s[k] = 0;
                s[b] = 1;
                if (s != dom[b]) { dom[b] = std::move(s); changed = true; }
            }
        }
        struct Loop { size_t header, size; std::vector<char> in; };
        std::vector<Loop> loops;
        for (size_t h = 0; h < nb; ++h) {
            Loop l{h, 1, std::vector<char>(nb, 0)};
            l.in[h] = 1;
            std::vector<uint32_t> work;
            for (const uint32_t p : blocks[h].pred) if (dom[p][h] && !l.in[p]) { l.in[p] = 1; work.push_back(p); }
            bool isLoop = !work.empty();
            for (const uint32_t p : blocks[h].pred) if (p == h) isLoop = true;
            while (!work.empty()) { const uint32_t b = work.back(); work.pop_back(); ++l.size; for (const uint32_t p : blocks[b].pred) if (!l.in[p]) { l.in[p] = 1; work.push_back(p); } }
            if (isLoop) loops.push_back(std::move(l));
        }
        std::stable_sort(loops.begin(), loops.end(), [](const Loop& a, const Loop& b) { return a.size > b.size; });   // outer loops first
        for (const Loop& l : loops) {
            for (size_t v = 0; v < views.size(); ++v) {
                bool used = false, killed = false;
                for (size_t b = 0; b < nb && !killed; ++b) {
                    if (!l.in[b]) continue;
                    for (uint32_t i = blocks[b].first; i < blocks[b].last && !killed; ++i) {
                        if (nodes[i].view == static_cast<int32_t>(v)) used = true;
                        if (kills(nodes[i], v)) killed = true;
                    }
                }
                if (!used || killed) continue;
                const auto& live = blocks[l.header].liveIn;
                if (!views[v].global && std::none_of(live.begin(), live.end(), [&](int32_t w) { return rootOf[static_cast<size_t>(w)] == static_cast<int32_t>(views[v].id); })) continue;
                bool outer = false;   // an enclosing loop loads it already
                for (const Loop& o : loops) {
                    const auto& h = blocks[o.header].hoist;
                    if (o.header != l.header && o.in[l.header] && std::find(h.begin(), h.end(), static_cast<int32_t>(v)) != h.end()) outer = true;
                }
                if (outer) continue;
                blocks[l.header].hoist.push_back(static_cast<int32_t>(v));
                blocks[l.header].loop = l.in;
            }
        }
    }
    // ---- an access loads its view unless every path has it
    std::vector<char> avail;
    auto stepAvail = [&](Node& n, bool mark) {
        if (n.view >= 0) {
            if (mark) n.loadView = !avail[static_cast<size_t>(n.view)];
            avail[static_cast<size_t>(n.view)] = 1;
        }
        for (size_t v = 0; v < views.size(); ++v) if (avail[v] && kills(n, v)) avail[v] = 0;
    };
    auto enter = [&](size_t b, std::vector<char>& s, const std::vector<std::vector<char>>& out) {   // edges into a loop pass its view loads
        if (blocks[b].hoist.empty()) return;
        for (const int32_t v : blocks[b].hoist) {
            bool ok = true;
            for (const uint32_t p : blocks[b].pred) if (blocks[b].loop[p] && !out[p][static_cast<size_t>(v)]) ok = false;
            s[static_cast<size_t>(v)] = ok;
        }
    };
    const auto availIn = dataflow(views.size(), avail, [&](const Node& n, uint32_t) { stepAvail(const_cast<Node&>(n), false); }, enter);
    for (size_t b = 0; b < nb; ++b) {
        avail = availIn[b];
        for (uint32_t i = blocks[b].first; i < blocks[b].last; ++i) stepAvail(nodes[i], true);
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Homes on the script stack
// ---------------------------------------------------------------------------------------------------------------------
void Flow::PlaceHomes() {
    auto home = [&](int32_t w) {
        if (w < 0 || webs[static_cast<size_t>(w)].ty != Ty::Ref) return;
        webs[static_cast<size_t>(w)].home = true;
        needsFrame = true;
    };
    std::vector<int32_t> live;   // Ref webs alive after the current operation
    for (const Block& b : blocks) {
        live.clear();
        for (const int32_t w : b.liveOut) if (webs[static_cast<size_t>(w)].ty == Ty::Ref) live.push_back(w);
        for (uint32_t i = b.last; i-- > b.first;) {
            const Node& n = nodes[i];
            for (const Opnd& o : n.def) {
                const auto it = std::find(live.begin(), live.end(), o.web);
                if (it != live.end()) live.erase(it);
            }
            const bool fused = static_cast<Op>(n.in.op) == Op::CallN && n.def.size() == 1 && n.def[0].web >= 0 && webs[static_cast<size_t>(n.def[0].web)].text;
            if (mi_.MayCollect(n.in) && !fused) {
                for (const int32_t w : live) home(w);
                // Operands stay reachable for as long as the operation needs them. (A called function looks after its own parameters, and Concat
                // copies its parts before it collects.)
                const Op op = static_cast<Op>(n.in.op);
                if (op != Op::Call && op != Op::Concat && op != Op::ConcatN) for (const Opnd& o : n.use) home(o.web);
                if (op == Op::CallN) for (const Opnd& o : n.def) home(o.web);   // the collection happens after the result is stored
            }
            switch (static_cast<Op>(n.in.op)) {   // operations that work on the frame
                case Op::ArrAdd: case Op::ArrResize: case Op::ArrAlgo: case Op::SpanFill: case Op::SpanCopy: case Op::SpanSlice: case Op::Spawn: case Op::StartNative: case Op::CancelAll:
                    needsFrame = true; break;
                default: break;
            }
            for (const Opnd& o : n.use)
                if (o.web >= 0 && webs[static_cast<size_t>(o.web)].ty == Ty::Ref && std::find(live.begin(), live.end(), o.web) == live.end()) live.push_back(o.web);
        }
    }
}

}  // namespace rscript::aot::gen
