// rscript_opt.cpp - bytecode optimizer (CompileOptions::optLevel >= 1).
//
// Runs on a freshly generated module, before verification. Per function:
//   1. inlining of small, non-recursive callees (the callee frame already overlaps the caller's registers, so an inlined body
//      is the callee code with every register operand shifted by the call's base register);
//   2. block-local copy propagation, dead-code elimination from a global liveness analysis, and "def forwarding"
//      (`Op t <- ..; Mov d <- t` becomes `Op d <- ..`).
// Instructions that can fault (checked integer arithmetic, divisions, array and native operations) are never removed, so the
// program's observable behaviour (results, faults, fault kinds) is unchanged. Coroutines and functions with `defer` are not
// touched. Inlined code keeps the callee's source locations; a fault inside it is reported in the caller's frame.
#ifndef RSCRIPT_INTERNAL
#define RSCRIPT_INTERNAL
#endif
#include "../rscript.h"

#include <algorithm>
#include <limits>
#include <numeric>
#include <unordered_map>

namespace rscript {
namespace detail {

namespace {

constexpr uint32_t kNone = 0xFFFFFFFFu;
constexpr size_t kInlineMaxInstrs = 48;        // largest callee that is inlined
constexpr size_t kCallerMaxInstrs = 6000;      // a caller stops growing here
constexpr uint32_t kMaxRegs = 60000;

struct DbgInfo { uint16_t file = 0; uint32_t line = 0; uint16_t col = 0; };

struct Fn {
    std::vector<Instr> code;      // jump targets are indices into this vector
    std::vector<DbgInfo> dbg;     // empty, or parallel to code
    uint32_t numRegs = 0;
    Instr tail;                   // the function's original last instruction (normally its Trap)
    bool eligible = false;        // may be rewritten
    bool inlinable = false;
    bool recursive = false;
    int state = 0;                // 0 new, 1 visiting, 2 done
};

struct Rng { uint32_t reg = 0; uint32_t n = 0; };

// Register effects of one instruction.
struct Eff {
    Rng use[4]; int nUse = 0;
    Rng def[4]; int nDef = 0;      // definite writes
    Rng weak[2]; int nWeak = 0;    // possible writes
    int64_t useAllFrom = -1;       // reads every register >= this
    int64_t clobberFrom = -1;      // every register >= this holds garbage afterwards
    uint8_t rw = 0;                // fields (bit0 a, bit1 b, bit2 c) that are plain register reads and may be renamed
    bool removable = false;        // no side effect, cannot fault: deletable when every definite write is dead
    bool jump = false;             // imm is a jump target
    bool term = false;             // control never continues with the next instruction
    bool defA = false;             // writes exactly register a, and nothing else
};

class Bits {
public:
    explicit Bits(size_t n = 0) : w_((n + 63) / 64, 0) {}
    bool Test(size_t i) const { return (w_[i >> 6] >> (i & 63)) & 1u; }
    void Set(size_t i) { w_[i >> 6] |= 1ull << (i & 63); }
    void Clear(size_t i) { w_[i >> 6] &= ~(1ull << (i & 63)); }
    bool Or(const Bits& o) {
        bool ch = false;
        for (size_t k = 0; k < w_.size(); ++k) { uint64_t v = w_[k] | o.w_[k]; if (v != w_[k]) { w_[k] = v; ch = true; } }
        return ch;
    }
private:
    std::vector<uint64_t> w_;
};

bool InFam(uint16_t o, Op base) { return o >= static_cast<uint16_t>(base) && o < static_cast<uint16_t>(base) + kNumericKinds; }
uint32_t KindOf(uint16_t o, Op base) { return o - static_cast<uint16_t>(base); }
bool IsFloatKind(uint32_t k) { return k >= 8; }

uint32_t CallParamSlots(const Module& m, const FunctionInfo& f) {
    uint32_t n = 0;
    for (TypeId t : f.params) n += m.types.Slots(t);
    return n;
}
uint32_t CallRetSlots(const Module& m, const FunctionInfo& f) { return (f.ret == tid::Void ? 0u : m.types.Slots(f.ret)) + f.outSlots; }

Eff GetEff(const Module& m, const Instr& in) {
    Eff e;
    const uint16_t o = in.op;
    const Op op = static_cast<Op>(o);
    auto use = [&](uint32_t r, uint32_t n = 1) { e.use[e.nUse++] = {r, n}; };
    auto def = [&](uint32_t r, uint32_t n = 1) { e.def[e.nDef++] = {r, n}; };
    auto weak = [&](uint32_t r, uint32_t n = 1) { e.weak[e.nWeak++] = {r, n}; };
    // dst a, sources b[, c]
    auto bin = [&](bool removable) { def(in.a); use(in.b); use(in.c); e.rw = 6; e.defA = true; e.removable = removable; };
    auto una = [&](bool removable) { def(in.a); use(in.b); e.rw = 2; e.defA = true; e.removable = removable; };
    auto jmp2 = [&]() { use(in.a); use(in.b); e.rw = 3; e.jump = true; };

    switch (op) {
        case Op::Nop: return e;
        case Op::Mov: una(true); return e;
        case Op::LoadK: case Op::LoadI: case Op::LoadStr: case Op::LoadG: def(in.a); e.defA = true; e.removable = true; return e;
        case Op::StoreG: case Op::StoreX: use(in.a); e.rw = 1; return e;
        case Op::LoadX: def(in.a); e.defA = true; return e;
        case Op::Jmp: e.jump = true; e.term = true; return e;
        case Op::JmpF: case Op::JmpT: use(in.a); e.rw = 1; e.jump = true; return e;
        case Op::Cvt: una(false); return e;
        case Op::BAndK: case Op::BOrK: case Op::BXorK: case Op::FAddK: case Op::FSubK: case Op::FMulK: case Op::FDivK: una(true); return e;
        case Op::JEqK: case Op::JNeK: case Op::JLtKS: case Op::JLeKS: case Op::JGtKS: case Op::JGeKS:
        case Op::JLtKU: case Op::JLeKU: case Op::JGtKU: case Op::JGeKU:
        case Op::FJLtK: case Op::FJLeK: case Op::FJGtK: case Op::FJGeK:
        case Op::FJNLtK: case Op::FJNLeK: case Op::FJNGtK: case Op::FJNGeK:
            use(in.a); e.rw = 1; e.jump = true; return e;
        case Op::BAnd: case Op::BOr: case Op::BXor: bin(true); return e;
        case Op::Not: una(true); return e;
        case Op::Concat: bin(false); return e;
        case Op::ConcatN: def(in.a); use(in.b, in.c); e.defA = true; return e;
        case Op::EqStr: case Op::NeStr: bin(true); return e;
        case Op::Call: {
            const FunctionInfo& fi = m.functions[static_cast<size_t>(in.imm)];
            uint32_t np = CallParamSlots(m, fi), rs = CallRetSlots(m, fi);
            if (np) use(in.a, np);
            if (rs) def(in.a, rs);
            e.clobberFrom = in.a;
            return e;
        }
        case Op::CallN: e.useAllFrom = in.a; e.clobberFrom = in.a; return e;
        case Op::Ret: use(in.a); e.rw = 1; e.term = true; return e;
        case Op::RetN: use(in.a, in.b); e.term = true; return e;
        case Op::RetV: case Op::Trap: e.term = true; return e;
        case Op::IdxMul: una(false); return e;
        case Op::LdIdx: def(in.a); use(in.c); e.useAllFrom = in.b; e.rw = 4; return e;
        case Op::StIdx: use(in.a); use(in.c); e.useAllFrom = in.b; weak(in.b, kNone / 2); e.rw = 5; return e;
        case Op::LdGIdx: def(in.a); use(in.c); e.rw = 4; return e;
        case Op::LdGA: def(in.a); use(in.c); e.rw = 4; return e;
        case Op::StGA: use(in.a); use(in.c); e.rw = 5; return e;
        case Op::LdRA: def(in.a); use(in.c); e.useAllFrom = in.b; e.rw = 4; return e;
        case Op::StRA: use(in.a); use(in.c); e.useAllFrom = in.b; weak(in.b, kNone / 2); e.rw = 5; return e;
        case Op::StGIdx: use(in.a); use(in.c); e.rw = 5; return e;
        case Op::ArrOff: case Op::ArrGet: def(in.a); use(in.b); use(in.c); e.rw = 6; e.defA = true; return e;
        case Op::ArrLd: def(in.a); use(in.b); use(in.c); e.rw = 6; e.defA = true; return e;
        case Op::ArrSt: case Op::ArrPut: use(in.a); use(in.b); use(in.c); e.rw = 7; return e;
        case Op::ArrLdF: def(in.a); use(in.b); use(in.c); e.rw = 6; e.defA = true; return e;
        case Op::ArrStF: use(in.a); use(in.b); use(in.c); e.rw = 7; return e;
        case Op::ArrLdN: def(in.a, static_cast<uint32_t>(in.imm)); use(in.b); use(in.c); e.rw = 6; return e;
        case Op::ArrStN: use(in.a, static_cast<uint32_t>(in.imm)); use(in.b); use(in.c); e.rw = 6; return e;
        case Op::ArrLen: case Op::ArrCopy: una(false); return e;
        case Op::SpanIdx: def(in.a); use(in.b, 3); use(in.c); e.rw = 4; e.defA = true; return e;
        case Op::SpanFill: use(in.a, 3); use(in.b, static_cast<uint32_t>(in.imm)); e.rw = 4; return e;
        case Op::SpanCopy: use(in.a, 3); use(in.b, 3); e.rw = 4; return e;
        case Op::SpanSlice: def(in.a, 3); use(in.b, 3); use(in.c, 2); return e;
        case Op::ArrAdd: use(in.a); use(in.b, static_cast<uint32_t>(in.imm & kArrStrideMask)); weak(in.a); return e;
        case Op::ArrRemove: use(in.a); use(in.b); e.rw = 2; return e;
        case Op::ArrAlgo: {
            // reads the array and its argument block; Insert may allocate (the handle changes); IndexOf / Contains write R[b]
            const uint32_t sub = in.c & 0xFFu, stride = static_cast<uint32_t>(in.imm & kArrStrideMask);
            use(in.a);
            weak(in.a);
            switch (sub) {
                case kAlgoInsert: use(in.b, 1 + stride); break;
                case kAlgoSwapRemove: use(in.b); break;
                case kAlgoSwap: case kAlgoRemoveRange: use(in.b, 2); break;
                case kAlgoAddRange: use(in.b, 3); break;
                case kAlgoIndexOf: case kAlgoContains: case kAlgoRemove: use(in.b); weak(in.b); break;
                case kAlgoSum: case kAlgoMin: case kAlgoMax: weak(in.b); break;
                case kAlgoMapGet: case kAlgoMapRemove: case kAlgoMapHas: use(in.b); weak(in.b); break;
                case kAlgoMapSet: use(in.b, stride); break;
                case kAlgoMapTryGet: use(in.b); weak(in.b, stride); break;
                default: break;
            }
            return e;
        }
        case Op::ArrClear: use(in.a); return e;
        case Op::ArrResize: case Op::ArrReserve: use(in.a); use(in.b); weak(in.a); e.rw = 2; return e;
        case Op::ArrFree: use(in.a); weak(in.a); return e;
        case Op::StartNative: def(in.a); e.useAllFrom = in.b; return e;   // the argument count is only known to the host registry
        case Op::Spawn: {
            const FunctionInfo& fi = m.functions[static_cast<size_t>(in.imm)];
            uint32_t np = CallParamSlots(m, fi);
            def(in.a);
            if (np) use(in.b, np);
            return e;
        }
        default: break;
    }
    // numeric families
    if (InFam(o, Op::Add_I8)) { bin(IsFloatKind(KindOf(o, Op::Add_I8))); return e; }
    if (InFam(o, Op::Sub_I8)) { bin(IsFloatKind(KindOf(o, Op::Sub_I8))); return e; }
    if (InFam(o, Op::Mul_I8)) { bin(IsFloatKind(KindOf(o, Op::Mul_I8))); return e; }
    if (InFam(o, Op::Div_I8)) { bin(IsFloatKind(KindOf(o, Op::Div_I8))); return e; }
    if (InFam(o, Op::Mod_I8)) { bin(false); return e; }
    if (InFam(o, Op::Neg_I8)) { una(IsFloatKind(KindOf(o, Op::Neg_I8))); return e; }
    if (InFam(o, Op::BNot_I8)) { una(true); return e; }
    if (InFam(o, Op::Shl_I8) || InFam(o, Op::Shr_I8)) { bin(false); return e; }
    if (InFam(o, Op::Eq_I8) || InFam(o, Op::Ne_I8) || InFam(o, Op::Lt_I8) || InFam(o, Op::Le_I8)) { bin(true); return e; }
    if (InFam(o, Op::AddK_I8) || InFam(o, Op::MulK_I8)) { una(false); return e; }
    if (InFam(o, Op::DivK_I8) || InFam(o, Op::ModK_I8)) { una(true); return e; }
    if (InFam(o, Op::IncJLt_I8)) { use(in.a); use(in.b); def(in.a); e.rw = 2; e.jump = true; return e; }
    if (InFam(o, Op::JEq_I8) || InFam(o, Op::JNe_I8) || InFam(o, Op::JLt_I8) || InFam(o, Op::JLe_I8) ||
        InFam(o, Op::JNLt_I8) || InFam(o, Op::JNLe_I8)) { jmp2(); return e; }
    // unknown opcode: assume the worst
    e.useAllFrom = 0;
    e.clobberFrom = 0;
    return e;
}

bool IsJumpOp(uint16_t op) { return Describe(op).imm == ImmKind::Jump; }

void ApplyBack(const Eff& e, Bits& live, uint32_t nregs) {
    for (int i = 0; i < e.nDef; ++i)
        for (uint32_t r = e.def[i].reg, k = 0; k < e.def[i].n && r < nregs; ++k, ++r) live.Clear(r);
    for (int i = 0; i < e.nUse; ++i)
        for (uint32_t r = e.use[i].reg, k = 0; k < e.use[i].n && r < nregs; ++k, ++r) live.Set(r);
    if (e.useAllFrom >= 0)
        for (uint32_t r = static_cast<uint32_t>(e.useAllFrom); r < nregs; ++r) live.Set(r);
}

// ---------------------------------------------------------------------------------------------------------------------
// Control flow
// ---------------------------------------------------------------------------------------------------------------------
std::vector<char> Leaders(const Module& m, const Fn& f) {
    const size_t n = f.code.size();
    std::vector<char> lead(n + 1, 0);
    if (n) lead[0] = 1;
    for (size_t i = 0; i < n; ++i) {
        Eff e = GetEff(m, f.code[i]);
        if (e.jump) lead[static_cast<size_t>(f.code[i].imm)] = 1;
        if ((e.jump || e.term) && i + 1 < n) lead[i + 1] = 1;
    }
    return lead;
}

// Removes the instructions flagged in `del`; jump targets move to the next surviving instruction.
void Compact(Fn& f, const std::vector<char>& del) {
    const size_t n = f.code.size();
    std::vector<uint32_t> map(n + 1, 0);
    uint32_t k = 0;
    for (size_t i = 0; i < n; ++i) { map[i] = k; if (!del[i]) ++k; }
    map[n] = k;
    std::vector<Instr> code;
    std::vector<DbgInfo> dbg;
    code.reserve(k);
    for (size_t i = 0; i < n; ++i) {
        if (del[i]) continue;
        Instr in = f.code[i];
        if (IsJumpOp(in.op)) in.imm = static_cast<int32_t>(map[static_cast<size_t>(in.imm)]);
        code.push_back(in);
        if (!f.dbg.empty()) dbg.push_back(f.dbg[i]);
    }
    f.code = std::move(code);
    f.dbg = std::move(dbg);
}

// Removes unreachable code, no-ops and jumps to the next instruction.
bool Cleanup(const Module& m, Fn& f) {
    bool changed = false;
    for (int round = 0; round < 8; ++round) {
        const size_t n = f.code.size();
        std::vector<char> reach(n, 0), del(n, 0);
        std::vector<size_t> work;
        if (n) { reach[0] = 1; work.push_back(0); }
        while (!work.empty()) {
            size_t i = work.back();
            work.pop_back();
            Eff e = GetEff(m, f.code[i]);
            auto go = [&](size_t t) { if (t < n && !reach[t]) { reach[t] = 1; work.push_back(t); } };
            if (e.jump) go(static_cast<size_t>(f.code[i].imm));
            if (!e.term) go(i + 1);
        }
        bool any = false;
        for (size_t i = 0; i < n; ++i) {
            if (!reach[i] || f.code[i].op == static_cast<uint16_t>(Op::Nop)) { del[i] = 1; any = true; continue; }
        }
        // a jump to the next surviving instruction
        for (size_t i = 0; i < n; ++i) {
            if (del[i] || f.code[i].op != static_cast<uint16_t>(Op::Jmp)) continue;
            size_t t = static_cast<size_t>(f.code[i].imm), j = i + 1;
            while (j < n && del[j]) ++j;
            size_t tt = t;
            while (tt < n && del[tt]) ++tt;
            if (tt == j) { del[i] = 1; any = true; }
        }
        if (!any) break;
        Compact(f, del);
        changed = true;
    }
    return changed;
}

// ---------------------------------------------------------------------------------------------------------------------
// Copy propagation (block-local)
// ---------------------------------------------------------------------------------------------------------------------
// A register that currently holds the value of a global slot (from a LoadG or a StoreG).
struct GlobalCopy {
    int32_t slot; uint32_t reg;
    bool operator==(const GlobalCopy& o) const { return slot == o.slot && reg == o.reg; }
};

// Effect of one instruction on the set of register copies of globals: overwritten registers lose their entry, calls may write
// any global, stores replace the entry of their slot.
void StepGlobalCopies(const Instr& in, const Eff& e, std::vector<GlobalCopy>& gcopies) {
    auto overwritten = [&](uint32_t r) {
        for (int i = 0; i < e.nDef; ++i) if (r >= e.def[i].reg && r < static_cast<uint64_t>(e.def[i].reg) + e.def[i].n) return true;
        for (int i = 0; i < e.nWeak; ++i) if (r >= e.weak[i].reg && r < static_cast<uint64_t>(e.weak[i].reg) + e.weak[i].n) return true;
        return e.clobberFrom >= 0 && r >= static_cast<uint64_t>(e.clobberFrom);
    };
    const uint16_t gop = in.op;
    const bool writesGlobals = gop == static_cast<uint16_t>(Op::Call) || gop == static_cast<uint16_t>(Op::CallN);
    size_t w = 0;
    for (const GlobalCopy& g : gcopies) {
        bool kill = writesGlobals || overwritten(g.reg);
        if (gop == static_cast<uint16_t>(Op::StoreG) && g.slot == in.imm) kill = true;
        if (gop == static_cast<uint16_t>(Op::StGIdx) && g.slot >= in.imm) kill = true;   // writes some slot at or above imm
        if (!kill) gcopies[w++] = g;
    }
    gcopies.resize(w);
    if ((gop == static_cast<uint16_t>(Op::LoadG) || gop == static_cast<uint16_t>(Op::StoreG)) && gcopies.size() < 64) {
        const GlobalCopy ng{in.imm, in.a};
        if (std::find(gcopies.begin(), gcopies.end(), ng) == gcopies.end()) gcopies.push_back(ng);
    }
}

// Which global copies hold on entry to each block (a copy survives when it holds on every path into the block).
std::vector<std::vector<GlobalCopy>> AvailableGlobalCopies(const Module& m, const Fn& f, const std::vector<char>& lead, std::vector<char>& visited) {
    const size_t n = f.code.size();
    std::vector<size_t> bstart, bend, blockOf(n + 1, 0);
    for (size_t i = 0; i < n; ++i) { if (lead[i]) bstart.push_back(i); blockOf[i] = bstart.size() - 1; }
    const size_t nb = bstart.size();
    bend.resize(nb);
    for (size_t b = 0; b < nb; ++b) bend[b] = b + 1 < nb ? bstart[b + 1] : n;
    std::vector<std::vector<size_t>> succ(nb);
    for (size_t b = 0; b < nb; ++b) {
        const Instr& last = f.code[bend[b] - 1];
        const Eff e = GetEff(m, last);
        if (e.jump) succ[b].push_back(blockOf[static_cast<size_t>(last.imm)]);
        if (!e.term && bend[b] < n) succ[b].push_back(b + 1);
    }
    std::vector<std::vector<GlobalCopy>> in(nb);
    visited.assign(nb, 0);
    if (nb == 0) return in;
    visited[0] = 1;
    for (bool again = true; again;) {
        again = false;
        for (size_t b = 0; b < nb; ++b) {
            if (!visited[b]) continue;
            std::vector<GlobalCopy> out = in[b];
            for (size_t i = bstart[b]; i < bend[b]; ++i) StepGlobalCopies(f.code[i], GetEff(m, f.code[i]), out);
            for (size_t sb : succ[b]) {
                if (!visited[sb]) { in[sb] = out; visited[sb] = 1; again = true; continue; }
                size_t w = 0;
                for (const GlobalCopy& g : in[sb]) if (std::find(out.begin(), out.end(), g) != out.end()) in[sb][w++] = g;
                if (w != in[sb].size()) { in[sb].resize(w); again = true; }
            }
        }
    }
    return in;
}

bool CopyProp(const Module& m, Fn& f) {
    const uint32_t nregs = f.numRegs;
    std::vector<uint32_t> copyOf(nregs, kNone);
    std::vector<uint32_t> touched;
    std::vector<char> lead = Leaders(m, f);
    bool changed = false;
    std::vector<GlobalCopy> gcopies;
    std::vector<char> blockVisited;
    const std::vector<std::vector<GlobalCopy>> availIn = AvailableGlobalCopies(m, f, lead, blockVisited);
    size_t blockNo = static_cast<size_t>(-1);
    auto resetAll = [&]() {
        for (uint32_t r : touched) copyOf[r] = kNone;
        touched.clear();
        ++blockNo;
        gcopies = blockNo < availIn.size() && blockVisited[blockNo] ? availIn[blockNo] : std::vector<GlobalCopy>();
    };
    auto invalidate = [&](uint64_t lo, uint64_t hi) {   // registers in [lo, hi)
        size_t w = 0;
        for (uint32_t x : touched) {
            uint32_t src = copyOf[x];
            if (src == kNone) continue;
            if ((x >= lo && x < hi) || (src >= lo && src < hi)) copyOf[x] = kNone;
            else touched[w++] = x;
        }
        touched.resize(w);
    };
    for (size_t idx = 0; idx < f.code.size(); ++idx) {
        if (lead[idx]) resetAll();
        Instr& in = f.code[idx];
        if (in.op == static_cast<uint16_t>(Op::LoadG)) {      // a second load of the same global in a block reuses the register
            for (const GlobalCopy& g : gcopies) {
                if (g.slot != in.imm) continue;
                if (g.reg == in.a) { in.op = static_cast<uint16_t>(Op::Nop); in.imm = 0; }
                else { const uint16_t dst = in.a; in = Instr(); in.op = static_cast<uint16_t>(Op::Mov); in.a = dst; in.b = static_cast<uint16_t>(g.reg); }
                changed = true;
                break;
            }
        }
        Eff e = GetEff(m, in);
        uint16_t* fld[3] = {&in.a, &in.b, &in.c};
        for (int k = 0; k < 3; ++k) {
            if (!(e.rw & (1 << k))) continue;
            uint32_t r = *fld[k];
            if (r < nregs && copyOf[r] != kNone && copyOf[r] != r) { *fld[k] = static_cast<uint16_t>(copyOf[r]); changed = true; }
        }
        e = GetEff(m, in);
        StepGlobalCopies(in, e, gcopies);
        for (int i = 0; i < e.nDef; ++i) invalidate(e.def[i].reg, static_cast<uint64_t>(e.def[i].reg) + e.def[i].n);
        for (int i = 0; i < e.nWeak; ++i) invalidate(e.weak[i].reg, static_cast<uint64_t>(e.weak[i].reg) + e.weak[i].n);
        if (e.clobberFrom >= 0) invalidate(static_cast<uint64_t>(e.clobberFrom), ~0ull);
        if (in.op == static_cast<uint16_t>(Op::Mov)) {
            if (in.a == in.b) { in.op = static_cast<uint16_t>(Op::Nop); changed = true; }
            else if (in.a < nregs && in.b < nregs) { copyOf[in.a] = in.b; touched.push_back(in.a); }
        }
    }
    return changed;
}

// ---------------------------------------------------------------------------------------------------------------------
// Liveness: dead-code elimination and def forwarding
// ---------------------------------------------------------------------------------------------------------------------
struct Block { size_t s = 0, e = 0; std::vector<size_t> succ; };

bool DeadAndForward(const Module& m, Fn& f) {
    const size_t n = f.code.size();
    if (n == 0) return false;
    const uint32_t nregs = f.numRegs;
    std::vector<char> lead = Leaders(m, f);
    std::vector<Block> blocks;
    std::vector<size_t> blockOf(n + 1, 0);
    for (size_t i = 0; i < n; ++i) {
        if (lead[i]) { if (!blocks.empty()) blocks.back().e = i; blocks.push_back(Block()); blocks.back().s = i; }
        blockOf[i] = blocks.size() - 1;
    }
    blocks.back().e = n;
    for (auto& b : blocks) {
        const Instr& last = f.code[b.e - 1];
        Eff e = GetEff(m, last);
        if (e.jump) b.succ.push_back(blockOf[static_cast<size_t>(last.imm)]);
        if (!e.term && b.e < n) b.succ.push_back(blockOf[b.e]);
    }
    std::vector<Bits> liveIn(blocks.size(), Bits(nregs)), liveOut(blocks.size(), Bits(nregs));
    for (bool ch = true; ch;) {
        ch = false;
        for (size_t bi = blocks.size(); bi-- > 0;) {
            Bits out(nregs);
            for (size_t s : blocks[bi].succ) out.Or(liveIn[s]);
            Bits in = out;
            for (size_t k = blocks[bi].e; k-- > blocks[bi].s;) ApplyBack(GetEff(m, f.code[k]), in, nregs);
            if (liveOut[bi].Or(out)) ch = true;
            if (liveIn[bi].Or(in)) ch = true;
        }
    }

    std::vector<char> del(n, 0);
    bool changed = false;
    for (size_t bi = 0; bi < blocks.size(); ++bi) {
        Bits live = liveOut[bi];
        for (size_t k = blocks[bi].e; k-- > blocks[bi].s;) {
            if (del[k]) continue;
            Instr& in = f.code[k];
            Eff e = GetEff(m, in);
            if (in.op == static_cast<uint16_t>(Op::Nop)) { del[k] = 1; changed = true; continue; }
            if (e.removable && e.nDef > 0) {
                bool dead = true;
                for (int i = 0; i < e.nDef && dead; ++i)
                    for (uint32_t r = e.def[i].reg, q = 0; q < e.def[i].n && r < nregs; ++q, ++r) if (live.Test(r)) { dead = false; break; }
                if (dead) { del[k] = 1; changed = true; continue; }
            }
            // def forwarding: `Op t <- ...; ...; Mov d <- t` with t dead afterwards  ->  `Op d <- ...`
            if (in.op == static_cast<uint16_t>(Op::Mov) && in.a != in.b && in.a < nregs && in.b < nregs && !live.Test(in.b)) {
                const uint32_t d = in.a, t = in.b;
                bool found = false;
                size_t at = 0;
                for (size_t q = k; q-- > blocks[bi].s;) {
                    if (del[q]) continue;
                    Eff x = GetEff(m, f.code[q]);
                    bool defT = false;
                    for (int i = 0; i < x.nDef; ++i) if (t >= x.def[i].reg && t < static_cast<uint64_t>(x.def[i].reg) + x.def[i].n) defT = true;
                    if (defT) {
                        found = x.defA && f.code[q].a == t && x.nWeak == 0 && x.clobberFrom < 0;
                        at = q;
                        break;
                    }
                    auto touches = [&](uint32_t r) {
                        for (int i = 0; i < x.nUse; ++i) if (r >= x.use[i].reg && r < static_cast<uint64_t>(x.use[i].reg) + x.use[i].n) return true;
                        for (int i = 0; i < x.nDef; ++i) if (r >= x.def[i].reg && r < static_cast<uint64_t>(x.def[i].reg) + x.def[i].n) return true;
                        for (int i = 0; i < x.nWeak; ++i) if (r >= x.weak[i].reg && r < static_cast<uint64_t>(x.weak[i].reg) + x.weak[i].n) return true;
                        if (x.useAllFrom >= 0 && r >= static_cast<uint64_t>(x.useAllFrom)) return true;
                        if (x.clobberFrom >= 0 && r >= static_cast<uint64_t>(x.clobberFrom)) return true;
                        return false;
                    };
                    if (touches(t) || touches(d)) break;
                }
                if (found) {
                    f.code[at].a = static_cast<uint16_t>(d);
                    del[k] = 1;
                    changed = true;
                    continue;
                }
            }
            ApplyBack(e, live, nregs);
        }
    }
    if (changed) Compact(f, del);
    return changed;
}

// ---------------------------------------------------------------------------------------------------------------------
// Constant propagation and folding (block-local): operands known from LoadI/LoadK become constant-operand instructions
// ---------------------------------------------------------------------------------------------------------------------
struct Consts {
    Module& m;
    std::unordered_map<uint64_t, int32_t> idx;
    explicit Consts(Module& mod) : m(mod) {
        for (size_t i = 0; i < m.constants.size(); ++i) idx.emplace(m.constants[i], static_cast<int32_t>(i));
    }
    int32_t Get(uint64_t bits) {
        auto it = idx.find(bits);
        if (it != idx.end()) return it->second;
        m.constants.push_back(bits);
        int32_t i = static_cast<int32_t>(m.constants.size() - 1);
        idx.emplace(bits, i);
        return i;
    }
};

void MakeConst(Consts& cs, Instr& in, uint32_t dst, uint64_t bits) {
    const int64_t sv = static_cast<int64_t>(bits);
    in = Instr();
    in.a = static_cast<uint16_t>(dst);
    if (sv >= std::numeric_limits<int32_t>::min() && sv <= std::numeric_limits<int32_t>::max()) {
        in.op = static_cast<uint16_t>(Op::LoadI);
        in.imm = static_cast<int32_t>(sv);
    } else {
        in.op = static_cast<uint16_t>(Op::LoadK);
        in.imm = cs.Get(bits);
    }
}

bool KindRange(uint32_t kind, int64_t v) {
    switch (kind) {
        case 0: return v >= -128 && v <= 127;
        case 1: return v >= -32768 && v <= 32767;
        case 2: return v >= std::numeric_limits<int32_t>::min() && v <= std::numeric_limits<int32_t>::max();
        case 4: return v >= 0 && v <= 255;
        case 5: return v >= 0 && v <= 65535;
        case 6: return v >= 0 && v <= static_cast<int64_t>(std::numeric_limits<uint32_t>::max());
        default: return false;
    }
}

// the constant as a 32-bit immediate operand (K forms); unsigned kinds need a non-negative value
bool SmallK(uint32_t kind, uint64_t bits, int32_t& k) {
    const int64_t v = static_cast<int64_t>(bits);
    if (kind > 7) return false;
    if (kind >= 4 && bits > static_cast<uint64_t>(std::numeric_limits<int32_t>::max())) return false;
    if (v < -static_cast<int64_t>(std::numeric_limits<int32_t>::max()) || v > std::numeric_limits<int32_t>::max()) return false;
    k = static_cast<int32_t>(v);
    return true;
}

bool EvalCmp(Op base, uint32_t kind, uint64_t x, uint64_t y, bool& jump) {
    bool lt, le, eq;
    if (kind <= 3) { int64_t a = static_cast<int64_t>(x), b = static_cast<int64_t>(y); lt = a < b; le = a <= b; eq = a == b; }
    else if (kind <= 7) { lt = x < y; le = x <= y; eq = x == y; }
    else if (kind == 8) { float a = Slot::FromU(x).F32(), b = Slot::FromU(y).F32(); lt = a < b; le = a <= b; eq = a == b; }
    else { double a = Slot::FromU(x).F64(), b = Slot::FromU(y).F64(); lt = a < b; le = a <= b; eq = a == b; }
    switch (base) {
        case Op::JEq_I8: jump = eq; return true;
        case Op::JNe_I8: jump = !eq; return true;
        case Op::JLt_I8: jump = lt; return true;
        case Op::JLe_I8: jump = le; return true;
        case Op::JNLt_I8: jump = !lt; return true;
        case Op::JNLe_I8: jump = !le; return true;
        default: return false;
    }
}

// Transfer function shared by the analysis and the rewriting loop: applies the effect of `in` to the constant state.
void ConstStep(const Module& m, const Instr& in, const Eff& e, uint32_t nregs, std::vector<uint64_t>& val, std::vector<char>& has) {
    auto kill = [&](uint64_t lo, uint64_t hi) {
        if (hi > nregs) hi = nregs;
        for (uint64_t r = lo; r < hi; ++r) has[static_cast<size_t>(r)] = 0;
    };
    // a Mov of a known register: remember the source value before the destination is invalidated
    bool movKnown = false;
    uint64_t movVal = 0;
    if (in.op == static_cast<uint16_t>(Op::Mov) && in.b < nregs && has[in.b]) { movKnown = true; movVal = val[in.b]; }
    for (int i = 0; i < e.nDef; ++i) kill(e.def[i].reg, static_cast<uint64_t>(e.def[i].reg) + e.def[i].n);
    for (int i = 0; i < e.nWeak; ++i) kill(e.weak[i].reg, static_cast<uint64_t>(e.weak[i].reg) + e.weak[i].n);
    if (e.clobberFrom >= 0) kill(static_cast<uint64_t>(e.clobberFrom), ~0ull);
    if (in.a >= nregs) return;
    if (in.op == static_cast<uint16_t>(Op::LoadI)) { val[in.a] = static_cast<uint64_t>(static_cast<int64_t>(in.imm)); has[in.a] = 1; }
    else if (in.op == static_cast<uint16_t>(Op::LoadK) && static_cast<size_t>(in.imm) < m.constants.size()) { val[in.a] = m.constants[static_cast<size_t>(in.imm)]; has[in.a] = 1; }
    else if (movKnown) { val[in.a] = movVal; has[in.a] = 1; }
}

bool ConstProp(Consts& cs, Fn& f) {
    const Module& m = cs.m;
    const size_t n = f.code.size();
    const uint32_t nregs = f.numRegs;
    if (n == 0 || nregs == 0) return false;

    // blocks and edges
    std::vector<char> lead = Leaders(m, f);
    std::vector<size_t> blockStart, blockOf(n + 1, 0);
    for (size_t i = 0; i < n; ++i) { if (lead[i]) blockStart.push_back(i); blockOf[i] = blockStart.size() - 1; }
    const size_t nb = blockStart.size();
    std::vector<size_t> blockEnd(nb);
    for (size_t b = 0; b < nb; ++b) blockEnd[b] = b + 1 < nb ? blockStart[b + 1] : n;
    std::vector<std::vector<size_t>> succ(nb);
    for (size_t b = 0; b < nb; ++b) {
        const Instr& last = f.code[blockEnd[b] - 1];
        const Eff e = GetEff(m, last);
        if (e.jump) succ[b].push_back(blockOf[static_cast<size_t>(last.imm)]);
        if (!e.term && blockEnd[b] < n) succ[b].push_back(b + 1);
    }

    // forward dataflow: a register is a known constant on entry to a block when every visited predecessor agrees
    std::vector<std::vector<uint64_t>> inVal(nb);
    std::vector<std::vector<char>> inHas(nb);
    std::vector<char> visited(nb, 0);
    inVal[0].assign(nregs, 0);
    inHas[0].assign(nregs, 0);
    visited[0] = 1;
    std::vector<uint64_t> val(nregs);
    std::vector<char> has(nregs);
    for (bool again = true; again;) {
        again = false;
        for (size_t b = 0; b < nb; ++b) {
            if (!visited[b]) continue;
            val = inVal[b];
            has = inHas[b];
            for (size_t i = blockStart[b]; i < blockEnd[b]; ++i) ConstStep(m, f.code[i], GetEff(m, f.code[i]), nregs, val, has);
            for (size_t sb : succ[b]) {
                if (!visited[sb]) { inVal[sb] = val; inHas[sb] = has; visited[sb] = 1; again = true; continue; }
                for (uint32_t r = 0; r < nregs; ++r) {
                    if (inHas[sb][r] && (!has[r] || val[r] != inVal[sb][r])) { inHas[sb][r] = 0; again = true; }
                }
            }
        }
    }

    bool changed = false;
    size_t curBlock = nb;   // sentinel: load the entry state when a block starts
    auto known = [&](uint32_t r, uint64_t& v) { if (r < nregs && has[r]) { v = val[r]; return true; } return false; };

    for (size_t idx = 0; idx < n; ++idx) {
        if (blockOf[idx] != curBlock) {
            curBlock = blockOf[idx];
            if (visited[curBlock]) { val = inVal[curBlock]; has = inHas[curBlock]; }
            else std::fill(has.begin(), has.end(), char(0));
        }
        Instr& in = f.code[idx];
        const uint16_t o = in.op;
        const Op op = static_cast<Op>(o);
        const Eff before = GetEff(m, in);
        uint64_t bv = 0, cv = 0, av = 0;
        // only registers the instruction reads as plain operands
        const bool kb = (before.rw & 2) && known(in.b, bv);
        const bool kc = (before.rw & 4) && known(in.c, cv);
        const bool ka = (before.rw & 1) && known(in.a, av);
        bool rewrote = false;
        auto setOp = [&](Op nop, uint32_t a, uint32_t b, uint32_t c, int32_t imm) {
            in.op = static_cast<uint16_t>(nop); in.a = static_cast<uint16_t>(a); in.b = static_cast<uint16_t>(b); in.c = static_cast<uint16_t>(c); in.imm = imm; rewrote = true;
        };

        // ---- three-register arithmetic -----------------------------------------------------------------------------
        static const Op arith[] = {Op::Add_I8, Op::Sub_I8, Op::Mul_I8, Op::Div_I8, Op::Mod_I8};
        for (int fi = 0; fi < 5 && !rewrote; ++fi) {
            if (!InFam(o, arith[fi])) continue;
            const uint32_t kind = KindOf(o, arith[fi]);
            const uint32_t d = in.a, rb = in.b, rc = in.c;
            if (kind >= 8) {
                if (fi == 4) break;
                if (kb && kc) {
                    uint64_t res;
                    if (kind == 8) {
                        float x = Slot::FromU(bv).F32(), y = Slot::FromU(cv).F32(), r = 0;
                        r = fi == 0 ? x + y : fi == 1 ? x - y : fi == 2 ? x * y : x / y;
                        res = Slot::FromF32(r).bits;
                    } else {
                        double x = Slot::FromU(bv).F64(), y = Slot::FromU(cv).F64(), r = 0;
                        r = fi == 0 ? x + y : fi == 1 ? x - y : fi == 2 ? x * y : x / y;
                        res = Slot::FromF64(r).bits;
                    }
                    MakeConst(cs, in, d, res);
                    rewrote = true;
                } else if (kind == 8) {
                    static const Op kops[] = {Op::FAddK, Op::FSubK, Op::FMulK, Op::FDivK};
                    if (kc) setOp(kops[fi], d, rb, 0, static_cast<int32_t>(static_cast<uint32_t>(cv)));
                    else if (kb && (fi == 0 || fi == 2)) setOp(kops[fi], d, rc, 0, static_cast<int32_t>(static_cast<uint32_t>(bv)));
                }
                break;
            }
            // integers
            if (kb && kc && fi <= 2 && kind != 3 && kind != 7) {
                int64_t x = static_cast<int64_t>(bv), y = static_cast<int64_t>(cv);
                bool ok = true;
                int64_t r = 0;
                if (kind == 6 && fi == 2) { uint64_t p = bv * cv; ok = p <= std::numeric_limits<uint32_t>::max(); r = static_cast<int64_t>(p); }
                else r = fi == 0 ? x + y : fi == 1 ? x - y : x * y;
                if (ok && KindRange(kind, r)) { MakeConst(cs, in, d, static_cast<uint64_t>(r)); rewrote = true; }
                break;
            }
            int32_t k = 0;
            const uint16_t addK = static_cast<uint16_t>(Op::AddK_I8) + static_cast<uint16_t>(kind);
            const uint16_t mulK = static_cast<uint16_t>(Op::MulK_I8) + static_cast<uint16_t>(kind);
            if (fi == 0) {          // add
                if (kc && SmallK(kind, cv, k)) setOp(static_cast<Op>(addK), d, rb, 0, k);
                else if (kb && SmallK(kind, bv, k)) setOp(static_cast<Op>(addK), d, rc, 0, k);
            } else if (fi == 1) {   // subtract: a + (-k)
                if (kc && SmallK(kind, cv, k)) setOp(static_cast<Op>(addK), d, rb, 0, -k);
            } else if (fi == 2) {   // multiply
                if (kc && SmallK(kind, cv, k)) setOp(static_cast<Op>(mulK), d, rb, 0, k);
                else if (kb && SmallK(kind, bv, k)) setOp(static_cast<Op>(mulK), d, rc, 0, k);
            } else if (kc && SmallK(kind, cv, k) && k >= 1) {   // divide / modulo
                const uint16_t base = static_cast<uint16_t>(fi == 3 ? Op::DivK_I8 : Op::ModK_I8);
                setOp(static_cast<Op>(base + kind), d, rb, 0, k);
            }
            break;
        }
        if (!rewrote) {
            if (op == Op::BAnd || op == Op::BOr || op == Op::BXor) {
                const Op kop = op == Op::BAnd ? Op::BAndK : op == Op::BOr ? Op::BOrK : Op::BXorK;
                const int64_t lim = std::numeric_limits<int32_t>::max();
                auto fits = [&](uint64_t v) { int64_t s = static_cast<int64_t>(v); return s >= -lim && s <= lim; };
                if (kc && fits(cv)) setOp(kop, in.a, in.b, 0, static_cast<int32_t>(static_cast<int64_t>(cv)));
                else if (kb && fits(bv)) setOp(kop, in.a, in.c, 0, static_cast<int32_t>(static_cast<int64_t>(bv)));
            } else if (op == Op::Mov && kb) {
                MakeConst(cs, in, in.a, bv);
                rewrote = true;
            } else if ((op == Op::JmpT || op == Op::JmpF) && ka) {
                const bool jump = (op == Op::JmpT) == (av != 0);
                if (jump) setOp(Op::Jmp, 0, 0, 0, in.imm); else setOp(Op::Nop, 0, 0, 0, 0);
            }
        }
        // ---- compare-and-branch --------------------------------------------------------------------------------------
        if (!rewrote) {
            static const Op jfam[] = {Op::JEq_I8, Op::JNe_I8, Op::JLt_I8, Op::JLe_I8, Op::JNLt_I8, Op::JNLe_I8};
            for (int fi = 0; fi < 6; ++fi) {
                if (!InFam(o, jfam[fi])) continue;
                const uint32_t kind = KindOf(o, jfam[fi]);
                const int32_t target = in.imm;
                if (ka && kb) {
                    bool jump = false;
                    if (EvalCmp(jfam[fi], kind, av, bv, jump)) {
                        if (jump) setOp(Op::Jmp, 0, 0, 0, target); else setOp(Op::Nop, 0, 0, 0, 0);
                    }
                    break;
                }
                if (!ka && !kb) break;
                const bool right = kb;                       // the constant is the second operand
                const uint32_t reg = right ? in.a : in.b;
                const uint64_t kv = right ? bv : av;
                if (kind == 8) {                             // float32: ordered compares only
                    if (fi < 2) break;
                    static const Op rightOps[] = {Op::FJLtK, Op::FJLeK, Op::FJNLtK, Op::FJNLeK};
                    static const Op leftOps[] = {Op::FJGtK, Op::FJGeK, Op::FJNGtK, Op::FJNGeK};
                    const uint32_t bits = static_cast<uint32_t>(kv);
                    setOp((right ? rightOps : leftOps)[fi - 2], reg, bits & 0xFFFFu, bits >> 16, target);
                    break;
                }
                int32_t k = 0;
                if (kind > 7 || !SmallK(kind, kv, k)) break;
                const bool uns = kind >= 4;
                Op nop;
                switch (fi) {
                    case 0: nop = Op::JEqK; break;
                    case 1: nop = Op::JNeK; break;
                    case 2: nop = right ? (uns ? Op::JLtKU : Op::JLtKS) : (uns ? Op::JGtKU : Op::JGtKS); break;
                    case 3: nop = right ? (uns ? Op::JLeKU : Op::JLeKS) : (uns ? Op::JGeKU : Op::JGeKS); break;
                    case 4: nop = right ? (uns ? Op::JGeKU : Op::JGeKS) : (uns ? Op::JLeKU : Op::JLeKS); break;
                    default: nop = right ? (uns ? Op::JGtKU : Op::JGtKS) : (uns ? Op::JLtKU : Op::JLtKS); break;
                }
                const uint32_t bits = static_cast<uint32_t>(k);
                setOp(nop, reg, bits & 0xFFFFu, bits >> 16, target);
                break;
            }
        }
        if (rewrote) changed = true;

        // ---- update knowledge --------------------------------------------------------------------------------------
        ConstStep(m, in, GetEff(m, in), nregs, val, has);
    }
    return changed;
}

// ---------------------------------------------------------------------------------------------------------------------
// Lane fusion (last pass): a run of identical float32 ops (or Movs) on consecutive registers becomes one instruction that
// performs the lanes in order, so the result is identical to the unfused sequence whatever the registers alias.
// ---------------------------------------------------------------------------------------------------------------------
bool FuseLanes(const Module& m, Fn& f) {
    const size_t n = f.code.size();
    std::vector<char> lead = Leaders(m, f);
    std::vector<char> del(n, 0);
    struct Fuse { Op scalar; Op fused; bool threeReg; };
    const uint16_t f32 = 8;
    static const Fuse table[] = {
        {static_cast<Op>(static_cast<uint16_t>(Op::Add_I8) + f32), Op::VAdd, true},
        {static_cast<Op>(static_cast<uint16_t>(Op::Sub_I8) + f32), Op::VSub, true},
        {static_cast<Op>(static_cast<uint16_t>(Op::Mul_I8) + f32), Op::VMul, true},
        {static_cast<Op>(static_cast<uint16_t>(Op::Div_I8) + f32), Op::VDiv, true},
        {Op::FAddK, Op::VAddK, false}, {Op::FSubK, Op::VSubK, false}, {Op::FMulK, Op::VMulK, false}, {Op::FDivK, Op::VDivK, false},
        {Op::Mov, Op::MovN, false},
    };
    bool changed = false;
    for (size_t i = 0; i < n; ++i) {
        if (del[i]) continue;
        const Fuse* fu = nullptr;
        for (const Fuse& t : table) if (f.code[i].op == static_cast<uint16_t>(t.scalar)) { fu = &t; break; }
        if (!fu) continue;
        const bool isMov = fu->scalar == Op::Mov;
        const size_t cap = isMov ? 16 : 8;
        size_t cnt = 1;
        while (cnt < cap && i + cnt < n && !lead[i + cnt]) {
            const Instr& x = f.code[i];
            const Instr& y = f.code[i + cnt];
            if (y.op != x.op || y.a != x.a + cnt || y.b != x.b + cnt) break;
            if (fu->threeReg && y.c != x.c + cnt) break;
            if (!fu->threeReg && !isMov && y.imm != x.imm) break;
            ++cnt;
        }
        if (cnt < 2) continue;
        Instr& x = f.code[i];
        x.op = static_cast<uint16_t>(fu->fused);
        if (fu->threeReg) x.imm = static_cast<int32_t>(cnt); else x.c = static_cast<uint16_t>(cnt);
        for (size_t k = 1; k < cnt; ++k) del[i + k] = 1;
        i += cnt - 1;
        changed = true;
    }
    if (changed) Compact(f, del);
    return changed;
}

void OptimizeFn(Consts& cs, Fn& f) {
    const Module& m = cs.m;
    Cleanup(m, f);
    for (int round = 0; round < 6; ++round) {
        bool ch = false;
        ch |= ConstProp(cs, f);
        ch |= CopyProp(m, f);
        ch |= Cleanup(m, f);
        ch |= DeadAndForward(m, f);
        ch |= Cleanup(m, f);
        if (!ch) break;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Inlining
// ---------------------------------------------------------------------------------------------------------------------
bool InlineInto(std::vector<Fn>& fns, size_t self) {
    Fn& f = fns[self];
    const size_t n = f.code.size();
    const bool hasDbg = !f.dbg.empty();
    std::vector<Instr> out;
    std::vector<DbgInfo> odbg;
    std::vector<char> orig;
    std::vector<uint32_t> map(n + 1, 0);
    bool any = false;
    uint32_t numRegs = f.numRegs;
    auto push = [&](const Instr& in, const DbgInfo& d, char isOrig) { out.push_back(in); orig.push_back(isOrig); if (hasDbg) odbg.push_back(d); };
    for (size_t idx = 0; idx < n; ++idx) {
        map[idx] = static_cast<uint32_t>(out.size());
        const Instr in = f.code[idx];
        const DbgInfo dbgHere = hasDbg ? f.dbg[idx] : DbgInfo();
        if (in.op == static_cast<uint16_t>(Op::Call)) {
            const size_t gi = static_cast<size_t>(in.imm);
            const Fn& g = fns[gi];
            if (gi != self && g.inlinable && out.size() + g.code.size() < kCallerMaxInstrs && static_cast<uint32_t>(in.a) + g.numRegs <= kMaxRegs) {
                const uint32_t base = in.a;
                const size_t start = out.size();
                std::vector<uint32_t> gmap(g.code.size() + 1, 0);
                std::vector<size_t> gJumps, retJumps;
                for (size_t k = 0; k < g.code.size(); ++k) {
                    gmap[k] = static_cast<uint32_t>(out.size());
                    Instr c = g.code[k];
                    const DbgInfo gd = (hasDbg && g.dbg.size() == g.code.size()) ? g.dbg[k] : dbgHere;
                    const Op cop = static_cast<Op>(c.op);
                    auto mov = [&](uint32_t dst, uint32_t src) { Instr mv; mv.op = static_cast<uint16_t>(Op::Mov); mv.a = static_cast<uint16_t>(dst); mv.b = static_cast<uint16_t>(src); push(mv, gd, 0); };
                    auto jmpEnd = [&]() { Instr j; j.op = static_cast<uint16_t>(Op::Jmp); retJumps.push_back(out.size()); push(j, gd, 0); };
                    if (cop == Op::Ret) { if (c.a != 0) mov(base, base + c.a); jmpEnd(); }
                    else if (cop == Op::RetN) { if (c.a != 0) for (uint32_t i = 0; i < c.b; ++i) mov(base + i, base + c.a + i); jmpEnd(); }
                    else if (cop == Op::RetV) { jmpEnd(); }
                    else {
                        OpDesc d = Describe(c.op);
                        if (d.regs & 1) c.a = static_cast<uint16_t>(c.a + base);
                        if (d.regs & 2) c.b = static_cast<uint16_t>(c.b + base);
                        if (d.regs & 4) c.c = static_cast<uint16_t>(c.c + base);
                        if (d.imm == ImmKind::Jump) gJumps.push_back(out.size());
                        push(c, gd, 0);
                    }
                }
                gmap[g.code.size()] = static_cast<uint32_t>(out.size());
                for (size_t at : gJumps) out[at].imm = static_cast<int32_t>(gmap[static_cast<size_t>(out[at].imm)]);
                for (size_t at : retJumps) out[at].imm = static_cast<int32_t>(out.size());
                numRegs = std::max(numRegs, base + g.numRegs);
                (void)start;
                any = true;
                continue;
            }
        }
        push(in, dbgHere, 1);
    }
    map[n] = static_cast<uint32_t>(out.size());
    if (!any) return false;
    for (size_t i = 0; i < out.size(); ++i)
        if (orig[i] && IsJumpOp(out[i].op)) out[i].imm = static_cast<int32_t>(map[static_cast<size_t>(out[i].imm)]);
    f.code = std::move(out);
    f.dbg = std::move(odbg);
    f.numRegs = numRegs;
    return true;
}

void Process(Consts& cs, std::vector<Fn>& fns, size_t i, std::vector<size_t>& stack) {
    Fn& f = fns[i];
    if (f.state == 2) return;
    f.state = 1;
    stack.push_back(i);
    if (f.eligible) {
        for (size_t k = 0; k < f.code.size(); ++k) {
            if (f.code[k].op != static_cast<uint16_t>(Op::Call)) continue;
            const size_t g = static_cast<size_t>(f.code[k].imm);
            if (fns[g].state == 1) {
                for (size_t q = stack.size(); q-- > 0;) { fns[stack[q]].recursive = true; if (stack[q] == g) break; }
            } else {
                Process(cs, fns, g, stack);
            }
        }
        InlineInto(fns, i);
        OptimizeFn(cs, fns[i]);
        Fn& done = fns[i];
        // the verifier wants the last instruction to be Ret/RetV/Trap/Jmp (not RetN): restore a trailing Trap
        if (!done.code.empty()) {
            const Op last = static_cast<Op>(done.code.back().op);
            if (last != Op::Ret && last != Op::RetV && last != Op::Trap && last != Op::Jmp) {
                done.code.push_back(done.tail);
                if (!done.dbg.empty()) done.dbg.push_back(done.dbg.back());
            }
        }
        bool hasSpawn = false;
        for (const Instr& in : done.code) if (in.op == static_cast<uint16_t>(Op::Spawn) || in.op == static_cast<uint16_t>(Op::StartNative)) hasSpawn = true;
        done.inlinable = !done.recursive && !hasSpawn && done.code.size() <= kInlineMaxInstrs;
    }
    fns[i].state = 2;
    stack.pop_back();
}

}  // namespace

void OptimizeModule(Module& m, int optLevel) {
    if (optLevel <= 0 || m.functions.empty() || m.code.empty()) return;
    const size_t nf = m.functions.size();
    // functions must tile the code vector in order
    std::vector<size_t> order(nf);
    std::iota(order.begin(), order.end(), size_t(0));
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return m.functions[a].codeStart < m.functions[b].codeStart; });
    uint32_t expect = 0;
    for (size_t i : order) {
        const FunctionInfo& fi = m.functions[i];
        if (fi.codeStart != expect || fi.codeEnd <= fi.codeStart) return;
        expect = fi.codeEnd;
    }
    if (expect != m.code.size()) return;
    const bool hasDbg = m.dbgLine.size() == m.code.size() && m.dbgFile.size() == m.code.size() && m.dbgCol.size() == m.code.size();

    std::vector<Fn> fns(nf);
    for (size_t i = 0; i < nf; ++i) {
        const FunctionInfo& fi = m.functions[i];
        Fn& f = fns[i];
        f.numRegs = fi.numRegs;
        bool ok = !fi.IsCoroutine() && fi.cleanups.empty() && fi.resumes.empty() && fi.numRegs <= kMaxRegs;
        for (uint32_t pc = fi.codeStart; pc < fi.codeEnd; ++pc) {
            Instr in = m.code[pc];
            const OpDesc d = Describe(in.op);
            if (!d.valid) { ok = false; }
            const Op op = static_cast<Op>(in.op);
            if (op == Op::DeferPush || op == Op::DeferRun || op == Op::DeferEnd || op == Op::AwaitTime || op == Op::AwaitFrames ||
                op == Op::AwaitTask || op == Op::AwaitCall || op == Op::StartNative) ok = false;
            if (d.valid && d.imm == ImmKind::Jump) {
                if (in.imm < static_cast<int32_t>(fi.codeStart) || in.imm >= static_cast<int32_t>(fi.codeEnd)) ok = false;
                in.imm -= static_cast<int32_t>(fi.codeStart);
            }
            if ((op == Op::Call || op == Op::Spawn) && (in.imm < 0 || static_cast<size_t>(in.imm) >= nf)) ok = false;
            f.code.push_back(in);
            if (hasDbg) f.dbg.push_back({m.dbgFile[pc], m.dbgLine[pc], m.dbgCol[pc]});
        }
        f.tail = f.code.back();
        f.eligible = ok;
    }

    std::vector<size_t> stack;
    Consts cs(m);
    for (size_t i = 0; i < nf; ++i) Process(cs, fns, i, stack);
    for (size_t i = 0; i < nf; ++i) if (fns[i].eligible) FuseLanes(m, fns[i]);

    // reassemble
    std::vector<Instr> code;
    std::vector<uint16_t> dfile, dcol;
    std::vector<uint32_t> dline;
    std::vector<uint32_t> newStart(nf, 0);
    for (size_t i : order) {
        FunctionInfo& fi = m.functions[i];
        Fn& f = fns[i];
        const uint32_t start = static_cast<uint32_t>(code.size());
        newStart[i] = start;
        const uint32_t oldStart = fi.codeStart;
        for (size_t k = 0; k < f.code.size(); ++k) {
            Instr in = f.code[k];
            if (IsJumpOp(in.op)) in.imm += static_cast<int32_t>(start);
            code.push_back(in);
            if (hasDbg) { dfile.push_back(f.dbg[k].file); dline.push_back(f.dbg[k].line); dcol.push_back(f.dbg[k].col); }
        }
        // code of functions that were not rewritten keeps its length, so resume and cleanup pcs only shift
        for (auto& rp : fi.resumes) rp.pc = rp.pc - oldStart + start;
        for (auto& cl : fi.cleanups) cl.pc = cl.pc - oldStart + start;
        fi.codeStart = start;
        fi.codeEnd = static_cast<uint32_t>(code.size());
        fi.numRegs = f.numRegs;
    }
    m.code = std::move(code);
    if (hasDbg) { m.dbgFile = std::move(dfile); m.dbgLine = std::move(dline); m.dbgCol = std::move(dcol); }
}

}  // namespace detail
}  // namespace rscript
