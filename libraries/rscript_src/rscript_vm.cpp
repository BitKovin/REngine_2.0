// rscript_vm.cpp - the interpreter.
//
// Design (see DesignAdditions.md section B):
//  * bytecode is verified once (VerifyModule); the loop does not re-check operands;
//  * opcodes are specialised per numeric kind; integer arithmetic is checked with portable range tests;
//  * budget "ticks" are charged only on backward jumps and calls;
//  * a frame's registers are addressed through a raw pointer refreshed when the stack may have moved;
//  * "worker mode" (async safe coroutines run through IThreadPool) never touches shared instance state:
//    any operation that would is handed back to the owner thread with RunStatus::NeedsOwner.
#ifndef RSCRIPT_INTERNAL
#define RSCRIPT_INTERNAL
#endif
#include "../rscript.h"

#include <algorithm>
#include <cmath>
#ifdef RSCRIPT_TRACE
#include <cstdio>
#endif

namespace rscript {
namespace detail {

namespace {

template <class T>
struct IntOps {
    static constexpr bool kSigned = std::is_signed_v<T>;
    static constexpr int kBits = static_cast<int>(sizeof(T) * 8);

    static T Load(Slot s) {
        if constexpr (kSigned) return static_cast<T>(s.I());
        else return static_cast<T>(s.U());
    }
    static Slot Store(T v) {
        if constexpr (kSigned) return Slot::FromI(static_cast<int64_t>(v));
        else return Slot::FromU(static_cast<uint64_t>(v));
    }

    // All checked operations return true on overflow.
    static bool Add(T a, T b, T& r) {
        if constexpr (sizeof(T) < 8) {
            if constexpr (kSigned) {
                int64_t x = static_cast<int64_t>(a) + static_cast<int64_t>(b);
                if (x < static_cast<int64_t>(std::numeric_limits<T>::min()) || x > static_cast<int64_t>(std::numeric_limits<T>::max())) return true;
                r = static_cast<T>(x);
                return false;
            } else {
                uint64_t x = static_cast<uint64_t>(a) + static_cast<uint64_t>(b);
                if (x > static_cast<uint64_t>(std::numeric_limits<T>::max())) return true;
                r = static_cast<T>(x);
                return false;
            }
        } else if constexpr (kSigned) {
            int64_t x;
            if (AddOv64(static_cast<int64_t>(a), static_cast<int64_t>(b), x)) return true;
            r = static_cast<T>(x);
            return false;
        } else {
            uint64_t x;
            if (AddOvU64(static_cast<uint64_t>(a), static_cast<uint64_t>(b), x)) return true;
            r = static_cast<T>(x);
            return false;
        }
    }
    static bool Sub(T a, T b, T& r) {
        if constexpr (sizeof(T) < 8) {
            if constexpr (kSigned) {
                int64_t x = static_cast<int64_t>(a) - static_cast<int64_t>(b);
                if (x < static_cast<int64_t>(std::numeric_limits<T>::min()) || x > static_cast<int64_t>(std::numeric_limits<T>::max())) return true;
                r = static_cast<T>(x);
                return false;
            } else {
                if (a < b) return true;
                r = static_cast<T>(a - b);
                return false;
            }
        } else if constexpr (kSigned) {
            int64_t x;
            if (SubOv64(static_cast<int64_t>(a), static_cast<int64_t>(b), x)) return true;
            r = static_cast<T>(x);
            return false;
        } else {
            uint64_t x;
            if (SubOvU64(static_cast<uint64_t>(a), static_cast<uint64_t>(b), x)) return true;
            r = static_cast<T>(x);
            return false;
        }
    }
    static bool Mul(T a, T b, T& r) {
        if constexpr (sizeof(T) < 8) {
            if constexpr (kSigned) {
                int64_t x = static_cast<int64_t>(a) * static_cast<int64_t>(b);
                if (x < static_cast<int64_t>(std::numeric_limits<T>::min()) || x > static_cast<int64_t>(std::numeric_limits<T>::max())) return true;
                r = static_cast<T>(x);
                return false;
            } else {
                uint64_t x = static_cast<uint64_t>(a) * static_cast<uint64_t>(b);
                if (x > static_cast<uint64_t>(std::numeric_limits<T>::max())) return true;
                r = static_cast<T>(x);
                return false;
            }
        } else if constexpr (kSigned) {
            int64_t x;
            if (MulOv64(static_cast<int64_t>(a), static_cast<int64_t>(b), x)) return true;
            r = static_cast<T>(x);
            return false;
        } else {
            uint64_t x;
            if (MulOvU64(static_cast<uint64_t>(a), static_cast<uint64_t>(b), x)) return true;
            r = static_cast<T>(x);
            return false;
        }
    }
    // b != 0 is guaranteed by the caller
    static bool Div(T a, T b, T& r) {
        if constexpr (kSigned) {
            if (a == std::numeric_limits<T>::min() && b == static_cast<T>(-1)) return true;
        }
        r = static_cast<T>(a / b);
        return false;
    }
    static T Mod(T a, T b) {
        if constexpr (kSigned) {
            if (b == static_cast<T>(-1)) return static_cast<T>(0);
        }
        return static_cast<T>(a % b);
    }
    static bool Neg(T a, T& r) {
        if constexpr (kSigned) {
            if (a == std::numeric_limits<T>::min()) return true;
            r = static_cast<T>(-a);
            return false;
        } else {
            (void)a; (void)r;
            return true;   // unsigned negation is rejected by the verifier; defensive
        }
    }
    static T BNot(T a) { return static_cast<T>(~static_cast<uint64_t>(a)); }
    static T Shl(T a, int c) { return static_cast<T>(static_cast<uint64_t>(a) << c); }
    static T Shr(T a, int c) {
        if constexpr (kSigned) return static_cast<T>(static_cast<int64_t>(a) >> c);
        else return static_cast<T>(static_cast<uint64_t>(a) >> c);
    }
    static bool AddK(T a, int32_t k, T& r) {
        if constexpr (sizeof(T) < 8) {
            int64_t x;
            if constexpr (kSigned) x = static_cast<int64_t>(a) + static_cast<int64_t>(k);
            else x = static_cast<int64_t>(static_cast<uint64_t>(a)) + static_cast<int64_t>(k);
            if (x < static_cast<int64_t>(std::numeric_limits<T>::min()) || x > static_cast<int64_t>(std::numeric_limits<T>::max())) return true;
            r = static_cast<T>(x);
            return false;
        } else if constexpr (kSigned) {
            int64_t x;
            if (AddOv64(static_cast<int64_t>(a), static_cast<int64_t>(k), x)) return true;
            r = static_cast<T>(x);
            return false;
        } else {
            uint64_t x;
            if (k >= 0) { if (AddOvU64(static_cast<uint64_t>(a), static_cast<uint64_t>(k), x)) return true; }
            else if (SubOvU64(static_cast<uint64_t>(a), static_cast<uint64_t>(-static_cast<int64_t>(k)), x)) return true;
            r = static_cast<T>(x);
            return false;
        }
    }
};

int BitsOfKind(TypeId t) { return 8 << ((t - tid::I8) & 3u); }

// Checked numeric conversion between the numeric type ids (I8..F64). Returns false when the value is not
// representable in the destination (including NaN to integer).
bool Convert(TypeId s, TypeId d, Slot in, Slot& out) {
    const bool sFloat = s >= tid::F32, dFloat = d >= tid::F32;
    const bool sSigned = s <= tid::I64, dSigned = d <= tid::I64;
    if (!sFloat) {
        if (dFloat) {
            if (d == tid::F32) out = Slot::FromF32(sSigned ? static_cast<float>(in.I()) : static_cast<float>(in.U()));
            else out = Slot::FromF64(sSigned ? static_cast<double>(in.I()) : static_cast<double>(in.U()));
            return true;
        }
        const int db = BitsOfKind(d);
        if (sSigned) {
            int64_t v = in.I();
            if (dSigned) {
                if (db < 64) { int64_t lim = static_cast<int64_t>(1) << (db - 1); if (v < -lim || v >= lim) return false; }
                out = Slot::FromI(v);
                return true;
            }
            if (v < 0) return false;
            if (db < 64 && static_cast<uint64_t>(v) > ((static_cast<uint64_t>(1) << db) - 1)) return false;
            out = Slot::FromU(static_cast<uint64_t>(v));
            return true;
        }
        uint64_t v = in.U();
        if (dSigned) {
            uint64_t mx = (static_cast<uint64_t>(1) << (db - 1)) - 1;
            if (v > mx) return false;
            out = Slot::FromI(static_cast<int64_t>(v));
            return true;
        }
        if (db < 64 && v > ((static_cast<uint64_t>(1) << db) - 1)) return false;
        out = Slot::FromU(v);
        return true;
    }
    const double v = (s == tid::F32) ? static_cast<double>(in.F32()) : in.F64();
    if (dFloat) {
        if (d == tid::F32) {
            if (s == tid::F32) { out = in; return true; }
            float f = static_cast<float>(v);
            if (std::isfinite(v) && !std::isfinite(f)) return false;
            out = Slot::FromF32(f);
            return true;
        }
        out = Slot::FromF64(v);
        return true;
    }
    if (std::isnan(v)) return false;
    const double t = std::trunc(v);
    const int db = BitsOfKind(d);
    if (dSigned) {
        double lim = std::ldexp(1.0, db - 1);
        if (t < -lim || t >= lim) return false;
        out = Slot::FromI(static_cast<int64_t>(t));
        return true;
    }
    double lim = std::ldexp(1.0, db);
    if (t < 0.0 || t >= lim) return false;
    out = Slot::FromU(static_cast<uint64_t>(t));
    return true;
}

void LocationOf(const Module& m, uint32_t pc, std::string& file, uint32_t& line, uint32_t& col) {
    file.clear();
    line = col = 0;
    if (pc < m.dbgLine.size()) {
        line = m.dbgLine[pc];
        col = m.dbgCol[pc];
        uint16_t fi = m.dbgFile[pc];
        if (fi < m.files.size()) file = m.files[fi];
    }
}

}  // namespace

Fault MakeFault(const Module& m, const ExecContext& ctx, FaultKind kind, const std::string& msg, uint32_t pc) {
    Fault f;
    f.kind = kind;
    f.message = msg;
    f.taskId = ctx.taskId;
    if (ctx.frames.empty()) return f;
    const size_t top = ctx.frames.size() - 1;
    f.function = m.functions[ctx.frames[top].func].name;
    LocationOf(m, pc, f.file, f.line, f.column);
    for (size_t i = ctx.frames.size(); i-- > 0;) {
        uint32_t at = (i == top) ? pc : (ctx.frames[i].pc > 0 ? ctx.frames[i].pc - 1 : 0);
        std::string file;
        uint32_t line, col;
        LocationOf(m, at, file, line, col);
        std::string entry = m.functions[ctx.frames[i].func].name;
        if (line) entry += " (" + file + ":" + std::to_string(line) + ")";
        f.callStack.push_back(std::move(entry));
    }
    return f;
}

bool PrepareCall(Instance& inst, ExecContext& ctx, uint32_t func, const Slot* args, size_t nargs) {
    const Module& m = *inst.GetImpl()->module;
    if (func >= m.functions.size()) return false;
    const FunctionInfo& fi = m.functions[func];
    if (nargs != fi.params.size()) return false;
    ctx.stack.assign(std::max<size_t>(fi.numRegs, 1), Slot());
    for (size_t i = 0; i < nargs; ++i) ctx.stack[i] = args[i];
    ctx.frames.clear();
    ctx.frames.reserve(8);
    Frame f;
    f.func = func;
    f.pc = fi.codeStart;
    f.base = 0;
    ctx.frames.push_back(f);
    ctx.defers.clear();
    ctx.cleanupRet.clear();
    ctx.ret = Slot();
    ctx.susp = SuspendInfo();
    if (ctx.fault.kind != FaultKind::None || !ctx.fault.message.empty()) ctx.fault = Fault();   // pooled contexts: skip the reset when clean
    return true;
}

void UnwindDefers(Instance& inst, ExecContext& ctx, std::vector<Fault>* secondary) {
    const Module& m = *inst.GetImpl()->module;
    Fault primary = ctx.fault;
    ctx.cleanupRet.clear();
    while (!ctx.defers.empty()) {
        DeferRec d = ctx.defers.back();
        ctx.defers.pop_back();
        if (d.frame >= ctx.frames.size()) continue;
        ctx.frames.resize(d.frame + 1);
        Frame& f = ctx.frames.back();
        const FunctionInfo& fi = m.functions[f.func];
        if (d.cleanup >= fi.cleanups.size()) continue;
        f.pc = fi.cleanups[d.cleanup].pc;
        ctx.cleanupRet.push_back(0xFFFFFFFFu);   // sentinel: stop when the cleanup block ends
        ctx.fuel = 100000;
        RunStatus st = RunContext(inst, ctx, false);
        if (st != RunStatus::Completed) {
            if (secondary) secondary->push_back(ctx.fault);
            ctx.cleanupRet.clear();
        }
    }
    ctx.cleanupRet.clear();
    ctx.fault = primary;
}

inline float BitsToF32(uint32_t u) { float f; std::memcpy(&f, &u, sizeof f); return f; }

#ifdef RSCRIPT_OPSTATS
uint64_t g_opCounts[65536];
#define RS_COUNT_OP(op) (++g_opCounts[op])
#else
#define RS_COUNT_OP(op) ((void)0)
#endif

// Dispatch. With GCC/Clang every handler ends in its own indirect jump (computed goto): each op gets its own branch
// predictor entry, which is considerably faster than one shared switch dispatch. Other compilers use a plain switch.
#if (defined(__GNUC__) || defined(__clang__)) && !defined(RSCRIPT_NO_THREADED)
#define RS_THREADED 1
#else
#define RS_THREADED 0
#endif

#if RS_THREADED
#define OP(NAME) L_##NAME:
#define DISPATCH() do { RS_COUNT_OP(ip->op); goto *kTable[ip->op]; } while (0)
#define NEXT() do { ++ip; DISPATCH(); } while (0)
#define JUMP_DISPATCH() DISPATCH()
#define RS_IN (*ip)
#else
#define OP(NAME) case Op::NAME:
#define NEXT() break
#define JUMP_DISPATCH() continue
#define RS_IN in
#endif

#define RS_CASES_SINT(N) OP(N##_I8) OP(N##_I16) OP(N##_I32) OP(N##_I64)
#define RS_CASES_UINT(N) OP(N##_U8) OP(N##_U16) OP(N##_U32) OP(N##_U64)
#define RS_CASES_INT(N) RS_CASES_SINT(N) RS_CASES_UINT(N)
#define RS_FOR_INT(X, N)                                                                                  \
    OP(N##_I8) X(int8_t) NEXT();   OP(N##_I16) X(int16_t) NEXT();                                          \
    OP(N##_I32) X(int32_t) NEXT(); OP(N##_I64) X(int64_t) NEXT();                                          \
    OP(N##_U8) X(uint8_t) NEXT();  OP(N##_U16) X(uint16_t) NEXT();                                         \
    OP(N##_U32) X(uint32_t) NEXT(); OP(N##_U64) X(uint64_t) NEXT();

#define FAULT(kind, msg)                  \
    do {                                  \
        fkind = (kind);                   \
        fmsg = (msg);                     \
        goto do_fault;                    \
    } while (0)

#define NEEDS_OWNER()                     \
    do {                                  \
        fr->pc = PC();                    \
        ctx.fuel = fuel;                  \
        return RunStatus::NeedsOwner;     \
    } while (0)

// NOTE: no do/while(0) wrapper here: the `continue` must apply to the dispatch loop.
#define TAKE_JUMP()                                                                                     \
    {                                                                                                   \
        const Instr* t_ = code + in.imm;                                                                \
        if (t_ <= ip) {                                                                                 \
            if (--fuel < 0) { fuel = 0; FAULT(FaultKind::BudgetExceeded, "execution budget exceeded (possible infinite loop)"); } \
        }                                                                                               \
        ip = t_;                                                                                        \
        JUMP_DISPATCH();                                                                                \
    }

#define DO_ADD(T) { T r_; if (IntOps<T>::Add(IntOps<T>::Load(R[in.b]), IntOps<T>::Load(R[in.c]), r_)) FAULT(FaultKind::IntegerOverflow, "integer overflow in addition"); R[in.a] = IntOps<T>::Store(r_); }
#define DO_SUB(T) { T r_; if (IntOps<T>::Sub(IntOps<T>::Load(R[in.b]), IntOps<T>::Load(R[in.c]), r_)) FAULT(FaultKind::IntegerOverflow, "integer overflow in subtraction"); R[in.a] = IntOps<T>::Store(r_); }
#define DO_MUL(T) { T r_; if (IntOps<T>::Mul(IntOps<T>::Load(R[in.b]), IntOps<T>::Load(R[in.c]), r_)) FAULT(FaultKind::IntegerOverflow, "integer overflow in multiplication"); R[in.a] = IntOps<T>::Store(r_); }
#define DO_DIV(T) { T x_ = IntOps<T>::Load(R[in.b]), y_ = IntOps<T>::Load(R[in.c]); if (y_ == 0) FAULT(FaultKind::DivideByZero, "integer division by zero"); T r_; if (IntOps<T>::Div(x_, y_, r_)) FAULT(FaultKind::IntegerOverflow, "integer overflow in division"); R[in.a] = IntOps<T>::Store(r_); }
#define DO_MOD(T) { T x_ = IntOps<T>::Load(R[in.b]), y_ = IntOps<T>::Load(R[in.c]); if (y_ == 0) FAULT(FaultKind::DivideByZero, "integer remainder by zero"); R[in.a] = IntOps<T>::Store(IntOps<T>::Mod(x_, y_)); }
#define DO_NEG(T) { T r_; if (IntOps<T>::Neg(IntOps<T>::Load(R[in.b]), r_)) FAULT(FaultKind::IntegerOverflow, "integer overflow in negation"); R[in.a] = IntOps<T>::Store(r_); }
#define DO_BNOT(T) { R[in.a] = IntOps<T>::Store(IntOps<T>::BNot(IntOps<T>::Load(R[in.b]))); }
#define DO_SHL(T) { int64_t c_ = R[in.c].I(); if (c_ < 0 || c_ >= IntOps<T>::kBits) FAULT(FaultKind::InvalidShift, "shift count out of range"); R[in.a] = IntOps<T>::Store(IntOps<T>::Shl(IntOps<T>::Load(R[in.b]), static_cast<int>(c_))); }
#define DO_SHR(T) { int64_t c_ = R[in.c].I(); if (c_ < 0 || c_ >= IntOps<T>::kBits) FAULT(FaultKind::InvalidShift, "shift count out of range"); R[in.a] = IntOps<T>::Store(IntOps<T>::Shr(IntOps<T>::Load(R[in.b]), static_cast<int>(c_))); }
#define DO_INCJLT(T) { T r_; if (IntOps<T>::AddK(IntOps<T>::Load(R[in.a]), 1, r_)) FAULT(FaultKind::IntegerOverflow, "integer overflow in loop counter"); R[in.a] = IntOps<T>::Store(r_); if (r_ < IntOps<T>::Load(R[in.b])) TAKE_JUMP(); }
#define DO_MULK(T) { T r_; if (IntOps<T>::Mul(IntOps<T>::Load(R[in.b]), static_cast<T>(in.imm), r_)) FAULT(FaultKind::IntegerOverflow, "integer overflow in multiplication"); R[in.a] = IntOps<T>::Store(r_); }
#define DO_DIVK(T) { R[in.a] = IntOps<T>::Store(static_cast<T>(IntOps<T>::Load(R[in.b]) / static_cast<T>(in.imm))); }
#define DO_MODK(T) { R[in.a] = IntOps<T>::Store(static_cast<T>(IntOps<T>::Load(R[in.b]) % static_cast<T>(in.imm))); }
#define KCONST() static_cast<int32_t>(static_cast<uint32_t>(in.b) | (static_cast<uint32_t>(in.c) << 16))
#define KF32C() BitsToF32(static_cast<uint32_t>(KCONST()))
#define KF32() BitsToF32(static_cast<uint32_t>(in.imm))
#define DO_ADDK(T) { T r_; if (IntOps<T>::AddK(IntOps<T>::Load(R[in.b]), in.imm, r_)) FAULT(FaultKind::IntegerOverflow, "integer overflow"); R[in.a] = IntOps<T>::Store(r_); }

namespace {

// ---- Op::ArrAlgo: Insert / swap-remove / Reverse / Swap / IndexOf / Contains / Sort / RemoveRange on a dynamic array ------
// Returns false and fills (kind, msg) when the operation faults. Kept out of the interpreter loop so that its own
// switch / loops cannot interfere with the dispatch macros.
bool IndexFault(uint64_t ix, uint64_t len, FaultKind& kind, std::string& msg) {
    kind = FaultKind::IndexOutOfRange;
    msg = "array index " + std::to_string(static_cast<int64_t>(ix)) + " is out of range (length " + std::to_string(len) + ")";
    return false;
}

// Strict weak order used by Sort (and equality by IndexOf / Contains) for one single-slot element kind.
// Floats: NaN sorts after every number and is never equal to anything; strings compare by bytes.
bool ElemLess(Instance::Impl& im, uint32_t kind, Slot a, Slot b) {
    switch (kind) {
        case kKindSigned: return a.I() < b.I();
        case kKindF32: { float x = a.F32(), y = b.F32(); return (!std::isnan(x) && std::isnan(y)) || x < y; }
        case kKindF64: { double x = a.F64(), y = b.F64(); return (!std::isnan(x) && std::isnan(y)) || x < y; }
        case kKindString: return im.Str(a) < im.Str(b);
        default: return a.U() < b.U();
    }
}
bool ElemEqual(Instance::Impl& im, uint32_t kind, Slot a, Slot b) {
    switch (kind) {
        case kKindF32: return a.F32() == b.F32();
        case kKindF64: return a.F64() == b.F64();
        case kKindString: return a.bits == b.bits || im.Str(a) == im.Str(b);
        default: return a.bits == b.bits;
    }
}

bool ArrAlgoExec(Instance::Impl& im, Slot* R, const Instr& in, FaultKind& fkind, std::string& fmsg) {
    const uint32_t stride = static_cast<uint32_t>(in.imm & kArrStrideMask);
    const bool noStr = (in.imm & kArrNoStrings) != 0;
    const uint32_t sub = in.c & 0xFFu, kind = in.c >> 8;
    std::string err;
    detail::ArrayBuf* ab = im.ArrGet(R[in.a]);
    if (!ab && R[in.a].bits != 0) { fkind = FaultKind::InvalidState; fmsg = "invalid dynamic array handle"; return false; }
    if (ab && ab->stride != stride) { fkind = FaultKind::InvalidState; fmsg = "array element size mismatch"; return false; }
    const uint64_t len = ab ? ab->data.size() / stride : 0;
    auto at = [&](uint64_t i) { return ab->data.begin() + static_cast<std::ptrdiff_t>(i * stride); };

    if (sub >= kAlgoMapGet && sub <= kAlgoMapTryGet) {
        // Map<K, V>: entries are sorted by key (single-slot keys at slot 0 of each entry); binary search for the first key >= k.
        const Slot key = R[in.b];
        uint64_t lo = 0, hi = len;
        while (lo < hi) {
            const uint64_t mid = lo + (hi - lo) / 2;
            if (ElemLess(im, kind, ab->data[mid * stride], key)) lo = mid + 1; else hi = mid;
        }
        const bool found = lo < len && ElemEqual(im, kind, ab->data[lo * stride], key);
        if (sub == kAlgoMapHas) { R[in.b] = Slot::FromB(found); return true; }
        if (sub == kAlgoMapGet) {
            if (!found) {
                fkind = FaultKind::KeyNotFound;
                fmsg = "key " + (kind == kKindString ? "\"" + std::string(im.Str(key)) + "\"" : kind == kKindSigned ? std::to_string(key.I()) : std::to_string(key.U())) + " is not in the map";
                return false;
            }
            R[in.b] = Slot::FromI(static_cast<int64_t>(lo));
            return true;
        }
        if (sub == kAlgoMapTryGet) {
            if (found) {
                for (uint32_t i = stride - 1; i >= 1; --i) R[in.b + i] = ab->data[lo * stride + i];   // the key slot is overwritten last
            } else {
                for (uint32_t i = 1; i < stride; ++i) R[in.b + i] = Slot::FromI(0);
            }
            R[in.b] = Slot::FromB(found);
            return true;
        }
        if (sub == kAlgoMapRemove) {
            if (found) {
                ab->data.erase(at(lo), at(lo + 1));
                im.arraySlotsLive -= stride;
            }
            R[in.b] = Slot::FromB(found);
            return true;
        }
        // kAlgoMapSet
        if (found) {
            for (uint32_t i = 1; i < stride; ++i) ab->data[lo * stride + i] = R[in.b + i];
            return true;
        }
        if (!ab) {   // an empty map: allocate the buffer first
            Slot out;
            if (!im.ArrAlloc(stride, 0, out, err, noStr)) { fkind = FaultKind::OutOfMemory; fmsg = err; return false; }
            R[in.a] = out;
            ab = im.ArrGet(out);
        }
        if (!im.ArrGrow(*ab, ab->data.size() + stride, err)) { fkind = FaultKind::OutOfMemory; fmsg = err; return false; }
        ab = im.ArrGet(R[in.a]);                      // the heap may have moved
        auto first = ab->data.begin() + static_cast<std::ptrdiff_t>(lo * stride);
        std::move_backward(first, ab->data.end() - static_cast<std::ptrdiff_t>(stride), ab->data.end());
        for (uint32_t i = 0; i < stride; ++i) first[i] = R[in.b + i];
        return true;
    }
    if (sub == kAlgoInsert) {
        const uint64_t ix = R[in.b].U();
        if (ix > len) return IndexFault(ix, len, fkind, fmsg);
        if (!ab) {   // an empty array: allocate the buffer first (ix is 0 here)
            Slot out;
            if (!im.ArrAlloc(stride, 0, out, err, noStr)) { fkind = FaultKind::OutOfMemory; fmsg = err; return false; }
            R[in.a] = out;
            ab = im.ArrGet(out);
        }
        if (!im.ArrGrow(*ab, ab->data.size() + stride, err)) { fkind = FaultKind::OutOfMemory; fmsg = err; return false; }
        ab = im.ArrGet(R[in.a]);                      // the heap may have moved
        auto first = ab->data.begin() + static_cast<std::ptrdiff_t>(ix * stride);
        std::move_backward(first, ab->data.end() - static_cast<std::ptrdiff_t>(stride), ab->data.end());
        for (uint32_t i = 0; i < stride; ++i) first[i] = R[in.b + 1 + i];
        return true;
    }
    if (sub == kAlgoSwapRemove) {
        const uint64_t ix = R[in.b].U();
        if (ix >= len) return IndexFault(ix, len, fkind, fmsg);
        if (ix + 1 != len) std::copy(at(len - 1), at(len), at(ix));
        ab->data.resize(ab->data.size() - stride);
        im.arraySlotsLive -= stride;
        return true;
    }
    if (sub == kAlgoReverse) {
        for (uint64_t i = 0, j = len; i + 1 < j; ++i, --j) std::swap_ranges(at(i), at(i + 1), at(j - 1));
        return true;
    }
    if (sub == kAlgoSwap) {
        const uint64_t i = R[in.b].U(), j = R[in.b + 1].U();
        if (i >= len) return IndexFault(i, len, fkind, fmsg);
        if (j >= len) return IndexFault(j, len, fkind, fmsg);
        if (i != j) std::swap_ranges(at(i), at(i + 1), at(j));
        return true;
    }
    if (sub == kAlgoIndexOf || sub == kAlgoContains) {
        const Slot v = R[in.b];
        int64_t found = -1;
        for (uint64_t i = 0; i < len; ++i) {
            if (ElemEqual(im, kind, ab->data[i], v)) { found = static_cast<int64_t>(i); break; }
        }
        R[in.b] = sub == kAlgoIndexOf ? Slot::FromI(found) : Slot::FromB(found >= 0);
        return true;
    }
    if (sub == kAlgoSum || sub == kAlgoMin || sub == kAlgoMax) {
        const bool fl = kind == kKindF32 || kind == kKindF64;
        if (sub == kAlgoSum) {
            if (kind == kKindF32) { float s = 0; for (uint64_t i = 0; i < len; ++i) s += ab->data[i].F32(); R[in.b] = Slot::FromF32(s); }
            else if (kind == kKindF64) { double s = 0; for (uint64_t i = 0; i < len; ++i) s += ab->data[i].F64(); R[in.b] = Slot::FromF64(s); }
            else if (kind == kKindSigned) {
                int64_t s = 0;
                for (uint64_t i = 0; i < len; ++i) {   // portable overflow check (no __builtin_add_overflow on MSVC)
                    const int64_t v = ab->data[i].I();
                    if (v > 0 ? s > std::numeric_limits<int64_t>::max() - v : s < std::numeric_limits<int64_t>::min() - v) { fkind = FaultKind::IntegerOverflow; fmsg = "integer overflow in Sum"; return false; }
                    s += v;
                }
                R[in.b] = Slot::FromI(s);
            } else {
                uint64_t s = 0;
                for (uint64_t i = 0; i < len; ++i) {
                    const uint64_t v = ab->data[i].U();
                    if (s > std::numeric_limits<uint64_t>::max() - v) { fkind = FaultKind::IntegerOverflow; fmsg = "integer overflow in Sum"; return false; }
                    s += v;
                }
                R[in.b] = Slot::FromU(s);
            }
            return true;
        }
        if (len == 0) { fkind = FaultKind::IndexOutOfRange; fmsg = std::string(sub == kAlgoMin ? "Min" : "Max") + " of an empty array"; return false; }
        Slot best = ab->data[0];
        for (uint64_t i = 0; i < len; ++i) {
            const Slot v = ab->data[i];
            if (fl) {   // a NaN anywhere makes the result NaN
                const bool nan = kind == kKindF32 ? std::isnan(v.F32()) : std::isnan(v.F64());
                if (nan) { best = v; break; }
            }
            if (sub == kAlgoMin ? ElemLess(im, kind, v, best) : ElemLess(im, kind, best, v)) best = v;
        }
        R[in.b] = best;
        return true;
    }
    if (sub == kAlgoSort) {
        if (len > 1) std::stable_sort(ab->data.begin(), ab->data.end(), [&](Slot a, Slot b) { return ElemLess(im, kind, a, b); });
        return true;
    }
    if (sub == kAlgoRemoveRange) {
        const uint64_t start = R[in.b].U(), count = R[in.b + 1].U();
        if (start > len) return IndexFault(start, len, fkind, fmsg);
        if (count > len - start) {
            fkind = FaultKind::IndexOutOfRange;
            fmsg = "cannot remove " + std::to_string(static_cast<int64_t>(count)) + " element(s) from index " + std::to_string(start) + " (length " + std::to_string(len) + ")";
            return false;
        }
        if (count > 0) {
            ab->data.erase(at(start), at(start + count));
            im.arraySlotsLive -= count * stride;
        }
        return true;
    }
    if (sub == kAlgoRemove) {
        const Slot v = R[in.b];
        int64_t found = -1;
        for (uint64_t i = 0; i < len; ++i) {
            if (ElemEqual(im, kind, ab->data[i], v)) { found = static_cast<int64_t>(i); break; }
        }
        if (found >= 0) {
            ab->data.erase(at(static_cast<uint64_t>(found)), at(static_cast<uint64_t>(found) + 1));
            im.arraySlotsLive -= stride;
        }
        R[in.b] = Slot::FromB(found >= 0);
        return true;
    }
    if (sub == kAlgoAddRange) {
        const uint64_t sfirst = R[in.b + 1].U(), slen = R[in.b + 2].U();
        if (slen == 0) return true;
        detail::ArrayBuf* sb = im.ArrGet(R[in.b]);
        if (!sb || sb->stride != stride || sfirst + slen > sb->data.size() / stride) {
            fkind = FaultKind::IndexOutOfRange;
            fmsg = "AddRange: the source span is outside its array (the array was freed or shrunk)";
            return false;
        }
        const size_t add = static_cast<size_t>(slen) * stride;
        std::vector<Slot> copy;
        if (sb == ab) copy.assign(sb->data.begin() + static_cast<std::ptrdiff_t>(sfirst * stride), sb->data.begin() + static_cast<std::ptrdiff_t>(sfirst * stride + add));   // a.AddRange(a): the buffer grows under the source
        if (!ab) {   // an empty destination: allocate its buffer first (the source cannot be the destination here)
            Slot out;
            if (!im.ArrAlloc(stride, 0, out, err, noStr)) { fkind = FaultKind::OutOfMemory; fmsg = err; return false; }
            R[in.a] = out;
            ab = im.ArrGet(out);
        }
        const size_t old = ab->data.size();
        if (!im.ArrGrow(*ab, old + add, err)) { fkind = FaultKind::OutOfMemory; fmsg = err; return false; }
        ab = im.ArrGet(R[in.a]);                      // the heap may have moved: fetch both buffers again
        sb = im.ArrGet(R[in.b]);
        const Slot* from = copy.empty() ? sb->data.data() + sfirst * stride : copy.data();
        std::copy(from, from + add, ab->data.begin() + static_cast<std::ptrdiff_t>(old));
        return true;
    }
    fkind = FaultKind::InvalidState;
    fmsg = "unknown array operation";
    return false;
}

}  // namespace

#if RS_THREADED
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"   // taking label addresses is a GNU extension
#define in (*ip)                              // handlers read the current instruction through `in`
#endif
RunStatus RunContext(Instance& inst, ExecContext& ctx, bool worker) {
    Instance::Impl& im = *inst.GetImpl();
    const Module& M = *im.module;
    const Instr* const code = M.code.data();
    const FunctionInfo* const funcs = M.functions.data();
    Slot* const G = im.globals.data();
    struct CtxScope {
        Instance::Impl& im_; bool on_;
        CtxScope(Instance::Impl& i, ExecContext* c, bool on) : im_(i), on_(on) { if (on_) im_.activeCtx.push_back(c); }
        ~CtxScope() { if (on_) im_.activeCtx.pop_back(); }
    } ctxScope(im, &ctx, !worker);   // GC roots for the dynamic-array heap (owner thread only)
    NativeCall call;
    call.instance = &inst;
    call.owner = im.owner;
    call.worker = worker;
    int64_t fuel = ctx.fuel;
    Frame* fr = &ctx.frames.back();
    const Instr* ip = code + fr->pc;
#define PC() static_cast<uint32_t>(ip - code)
    Slot* R = ctx.stack.data() + fr->base;
    FaultKind fkind = FaultKind::None;
    std::string fmsg;
    std::string err, joined;   // handler scratch: declared here so a handler never owns a non-trivial local when it jumps on

    // BEGIN DISPATCH
#if RS_THREADED
    static const void* const kTable[] = {
// BEGIN OPTABLE
    &&L_Nop, &&L_Mov, &&L_LoadK, &&L_LoadI, &&L_LoadStr, &&L_LoadG,
    &&L_StoreG, &&L_LoadX, &&L_StoreX, &&L_Jmp, &&L_JmpF, &&L_JmpT,
    &&L_Cvt, &&L_Add_I8, &&L_Add_I16, &&L_Add_I32, &&L_Add_I64, &&L_Add_U8,
    &&L_Add_U16, &&L_Add_U32, &&L_Add_U64, &&L_Add_F32, &&L_Add_F64, &&L_Sub_I8,
    &&L_Sub_I16, &&L_Sub_I32, &&L_Sub_I64, &&L_Sub_U8, &&L_Sub_U16, &&L_Sub_U32,
    &&L_Sub_U64, &&L_Sub_F32, &&L_Sub_F64, &&L_Mul_I8, &&L_Mul_I16, &&L_Mul_I32,
    &&L_Mul_I64, &&L_Mul_U8, &&L_Mul_U16, &&L_Mul_U32, &&L_Mul_U64, &&L_Mul_F32,
    &&L_Mul_F64, &&L_Div_I8, &&L_Div_I16, &&L_Div_I32, &&L_Div_I64, &&L_Div_U8,
    &&L_Div_U16, &&L_Div_U32, &&L_Div_U64, &&L_Div_F32, &&L_Div_F64, &&L_Mod_I8,
    &&L_Mod_I16, &&L_Mod_I32, &&L_Mod_I64, &&L_Mod_U8, &&L_Mod_U16, &&L_Mod_U32,
    &&L_Mod_U64, &&L_invalid, &&L_invalid, &&L_Neg_I8, &&L_Neg_I16, &&L_Neg_I32,
    &&L_Neg_I64, &&L_Neg_U8, &&L_Neg_U16, &&L_Neg_U32, &&L_Neg_U64, &&L_Neg_F32,
    &&L_Neg_F64, &&L_BNot_I8, &&L_BNot_I16, &&L_BNot_I32, &&L_BNot_I64, &&L_BNot_U8,
    &&L_BNot_U16, &&L_BNot_U32, &&L_BNot_U64, &&L_invalid, &&L_invalid, &&L_Shl_I8,
    &&L_Shl_I16, &&L_Shl_I32, &&L_Shl_I64, &&L_Shl_U8, &&L_Shl_U16, &&L_Shl_U32,
    &&L_Shl_U64, &&L_invalid, &&L_invalid, &&L_Shr_I8, &&L_Shr_I16, &&L_Shr_I32,
    &&L_Shr_I64, &&L_Shr_U8, &&L_Shr_U16, &&L_Shr_U32, &&L_Shr_U64, &&L_invalid,
    &&L_invalid, &&L_Eq_I8, &&L_Eq_I16, &&L_Eq_I32, &&L_Eq_I64, &&L_Eq_U8,
    &&L_Eq_U16, &&L_Eq_U32, &&L_Eq_U64, &&L_Eq_F32, &&L_Eq_F64, &&L_Ne_I8,
    &&L_Ne_I16, &&L_Ne_I32, &&L_Ne_I64, &&L_Ne_U8, &&L_Ne_U16, &&L_Ne_U32,
    &&L_Ne_U64, &&L_Ne_F32, &&L_Ne_F64, &&L_Lt_I8, &&L_Lt_I16, &&L_Lt_I32,
    &&L_Lt_I64, &&L_Lt_U8, &&L_Lt_U16, &&L_Lt_U32, &&L_Lt_U64, &&L_Lt_F32,
    &&L_Lt_F64, &&L_Le_I8, &&L_Le_I16, &&L_Le_I32, &&L_Le_I64, &&L_Le_U8,
    &&L_Le_U16, &&L_Le_U32, &&L_Le_U64, &&L_Le_F32, &&L_Le_F64, &&L_AddK_I8,
    &&L_AddK_I16, &&L_AddK_I32, &&L_AddK_I64, &&L_AddK_U8, &&L_AddK_U16, &&L_AddK_U32,
    &&L_AddK_U64, &&L_invalid, &&L_invalid, &&L_JEq_I8, &&L_JEq_I16, &&L_JEq_I32,
    &&L_JEq_I64, &&L_JEq_U8, &&L_JEq_U16, &&L_JEq_U32, &&L_JEq_U64, &&L_JEq_F32,
    &&L_JEq_F64, &&L_JNe_I8, &&L_JNe_I16, &&L_JNe_I32, &&L_JNe_I64, &&L_JNe_U8,
    &&L_JNe_U16, &&L_JNe_U32, &&L_JNe_U64, &&L_JNe_F32, &&L_JNe_F64, &&L_JLt_I8,
    &&L_JLt_I16, &&L_JLt_I32, &&L_JLt_I64, &&L_JLt_U8, &&L_JLt_U16, &&L_JLt_U32,
    &&L_JLt_U64, &&L_JLt_F32, &&L_JLt_F64, &&L_JLe_I8, &&L_JLe_I16, &&L_JLe_I32,
    &&L_JLe_I64, &&L_JLe_U8, &&L_JLe_U16, &&L_JLe_U32, &&L_JLe_U64, &&L_JLe_F32,
    &&L_JLe_F64, &&L_JNLt_I8, &&L_JNLt_I16, &&L_JNLt_I32, &&L_JNLt_I64, &&L_JNLt_U8,
    &&L_JNLt_U16, &&L_JNLt_U32, &&L_JNLt_U64, &&L_JNLt_F32, &&L_JNLt_F64, &&L_JNLe_I8,
    &&L_JNLe_I16, &&L_JNLe_I32, &&L_JNLe_I64, &&L_JNLe_U8, &&L_JNLe_U16, &&L_JNLe_U32,
    &&L_JNLe_U64, &&L_JNLe_F32, &&L_JNLe_F64, &&L_IncJLt_I8, &&L_IncJLt_I16, &&L_IncJLt_I32,
    &&L_IncJLt_I64, &&L_IncJLt_U8, &&L_IncJLt_U16, &&L_IncJLt_U32, &&L_IncJLt_U64, &&L_invalid,
    &&L_invalid, &&L_MulK_I8, &&L_MulK_I16, &&L_MulK_I32, &&L_MulK_I64, &&L_MulK_U8,
    &&L_MulK_U16, &&L_MulK_U32, &&L_MulK_U64, &&L_invalid, &&L_invalid, &&L_DivK_I8,
    &&L_DivK_I16, &&L_DivK_I32, &&L_DivK_I64, &&L_DivK_U8, &&L_DivK_U16, &&L_DivK_U32,
    &&L_DivK_U64, &&L_invalid, &&L_invalid, &&L_ModK_I8, &&L_ModK_I16, &&L_ModK_I32,
    &&L_ModK_I64, &&L_ModK_U8, &&L_ModK_U16, &&L_ModK_U32, &&L_ModK_U64, &&L_invalid,
    &&L_invalid, &&L_BAndK, &&L_BOrK, &&L_BXorK, &&L_FAddK, &&L_FSubK,
    &&L_FMulK, &&L_FDivK, &&L_JEqK, &&L_JNeK, &&L_JLtKS, &&L_JLeKS,
    &&L_JGtKS, &&L_JGeKS, &&L_JLtKU, &&L_JLeKU, &&L_JGtKU, &&L_JGeKU,
    &&L_FJLtK, &&L_FJLeK, &&L_FJGtK, &&L_FJGeK, &&L_FJNLtK, &&L_FJNLeK,
    &&L_FJNGtK, &&L_FJNGeK, &&L_BAnd, &&L_BOr, &&L_BXor, &&L_Not,
    &&L_Concat, &&L_EqStr, &&L_NeStr, &&L_Call, &&L_CallN, &&L_Ret,
    &&L_RetN, &&L_RetV, &&L_IdxMul, &&L_LdIdx, &&L_StIdx, &&L_LdGIdx,
    &&L_StGIdx, &&L_ArrOff, &&L_ArrLd, &&L_ArrSt, &&L_ArrLen, &&L_ArrCopy,
    &&L_ArrAdd, &&L_ArrRemove, &&L_ArrClear, &&L_ArrResize, &&L_ArrReserve, &&L_ArrGet,
    &&L_ArrPut, &&L_ArrLdF, &&L_ArrStF, &&L_ArrLdN, &&L_ArrStN, &&L_SpanIdx,
    &&L_SpanFill, &&L_SpanCopy, &&L_SpanSlice, &&L_VAdd, &&L_VSub, &&L_VMul,
    &&L_VDiv, &&L_VAddK, &&L_VSubK, &&L_VMulK, &&L_VDivK, &&L_MovN,
    &&L_ConcatN, &&L_LdGA, &&L_StGA, &&L_LdRA, &&L_StRA, &&L_ArrFree,
    &&L_Spawn, &&L_StartNative, &&L_AwaitTime, &&L_AwaitFrames, &&L_AwaitTask, &&L_AwaitCall,
    &&L_AwaitAny, &&L_CancelAll, &&L_DeferPush, &&L_DeferRun, &&L_DeferEnd, &&L_Trap,
    &&L_ArrAlgo,
    // END OPTABLE
    };
    static_assert(sizeof(kTable) / sizeof(kTable[0]) == static_cast<size_t>(Op::OpCount), "run tools/gen_optable.py: the dispatch table must match enum class Op");
    JUMP_DISPATCH();
    {
#else
    for (;;) {
        const Instr& in = *ip;
        RS_COUNT_OP(in.op);
#ifdef RSCRIPT_TRACE
        std::fprintf(stderr, "[vm] pc=%u %s a=%u b=%u c=%u imm=%d | R0=%lld R1=%lld R2=%lld R3=%lld\n", PC(), OpName(static_cast<Op>(in.op)), in.a, in.b, in.c, in.imm, (long long)R[0].I(), (long long)R[1].I(), (long long)R[2].I(), (long long)R[3].I());
#endif
        switch (static_cast<Op>(in.op)) {
#endif
// BEGIN HANDLERS
            OP(Nop) NEXT();
            OP(Mov) R[RS_IN.a] = R[RS_IN.b]; NEXT();
            OP(MovN) { const uint32_t n_ = RS_IN.c; for (uint32_t i_ = 0; i_ < n_; ++i_) R[RS_IN.a + i_] = R[RS_IN.b + i_]; NEXT(); }
            OP(VAdd) { const uint32_t n_ = static_cast<uint32_t>(RS_IN.imm); for (uint32_t i_ = 0; i_ < n_; ++i_) R[RS_IN.a + i_] = Slot::FromF32(R[RS_IN.b + i_].F32() + R[RS_IN.c + i_].F32()); NEXT(); }
            OP(VSub) { const uint32_t n_ = static_cast<uint32_t>(RS_IN.imm); for (uint32_t i_ = 0; i_ < n_; ++i_) R[RS_IN.a + i_] = Slot::FromF32(R[RS_IN.b + i_].F32() - R[RS_IN.c + i_].F32()); NEXT(); }
            OP(VMul) { const uint32_t n_ = static_cast<uint32_t>(RS_IN.imm); for (uint32_t i_ = 0; i_ < n_; ++i_) R[RS_IN.a + i_] = Slot::FromF32(R[RS_IN.b + i_].F32() * R[RS_IN.c + i_].F32()); NEXT(); }
            OP(VDiv) { const uint32_t n_ = static_cast<uint32_t>(RS_IN.imm); for (uint32_t i_ = 0; i_ < n_; ++i_) R[RS_IN.a + i_] = Slot::FromF32(R[RS_IN.b + i_].F32() / R[RS_IN.c + i_].F32()); NEXT(); }
            OP(VAddK) { const uint32_t n_ = RS_IN.c; const float k_ = KF32(); for (uint32_t i_ = 0; i_ < n_; ++i_) R[RS_IN.a + i_] = Slot::FromF32(R[RS_IN.b + i_].F32() + k_); NEXT(); }
            OP(VSubK) { const uint32_t n_ = RS_IN.c; const float k_ = KF32(); for (uint32_t i_ = 0; i_ < n_; ++i_) R[RS_IN.a + i_] = Slot::FromF32(R[RS_IN.b + i_].F32() - k_); NEXT(); }
            OP(VMulK) { const uint32_t n_ = RS_IN.c; const float k_ = KF32(); for (uint32_t i_ = 0; i_ < n_; ++i_) R[RS_IN.a + i_] = Slot::FromF32(R[RS_IN.b + i_].F32() * k_); NEXT(); }
            OP(VDivK) { const uint32_t n_ = RS_IN.c; const float k_ = KF32(); for (uint32_t i_ = 0; i_ < n_; ++i_) R[RS_IN.a + i_] = Slot::FromF32(R[RS_IN.b + i_].F32() / k_); NEXT(); }
            OP(LoadK) R[RS_IN.a].bits = M.constants[static_cast<size_t>(RS_IN.imm)]; NEXT();
            OP(LoadI) R[RS_IN.a] = Slot::FromI(static_cast<int64_t>(RS_IN.imm)); NEXT();
            OP(LoadStr) R[RS_IN.a] = Slot::FromU(static_cast<uint64_t>(RS_IN.imm)); NEXT();
            OP(LoadG)
                if (worker) NEEDS_OWNER();
                R[RS_IN.a] = G[RS_IN.imm];
                NEXT();
            OP(StoreG)
                if (worker) NEEDS_OWNER();
                G[RS_IN.imm] = R[RS_IN.a];
                NEXT();
            OP(IdxMul) {
                uint64_t ix = R[RS_IN.b].U();
                if (ix >= static_cast<uint64_t>(static_cast<uint32_t>(RS_IN.imm)))
                    FAULT(FaultKind::IndexOutOfRange, "array index " + std::to_string(R[RS_IN.b].I()) + " is out of range (length " + std::to_string(RS_IN.imm) + ")");
                R[RS_IN.a] = Slot::FromU(ix * RS_IN.c);
                NEXT();
            }
            OP(LdIdx) {
                uint64_t pos = static_cast<uint64_t>(RS_IN.b) + R[RS_IN.c].U() + static_cast<uint64_t>(RS_IN.imm);
                if (R[RS_IN.c].U() > 0xFFFFFFFFull || static_cast<uint64_t>(R - ctx.stack.data()) + pos >= ctx.stack.size()) FAULT(FaultKind::InvalidBytecode, "array access outside the stack");
                R[RS_IN.a] = R[pos];
                NEXT();
            }
            OP(StIdx) {
                uint64_t pos = static_cast<uint64_t>(RS_IN.b) + R[RS_IN.c].U() + static_cast<uint64_t>(RS_IN.imm);
                if (R[RS_IN.c].U() > 0xFFFFFFFFull || static_cast<uint64_t>(R - ctx.stack.data()) + pos >= ctx.stack.size()) FAULT(FaultKind::InvalidBytecode, "array access outside the stack");
                R[pos] = R[RS_IN.a];
                NEXT();
            }
            OP(LdGIdx) {
                if (worker) NEEDS_OWNER();
                uint64_t pos = static_cast<uint64_t>(RS_IN.imm) + R[RS_IN.c].U();
                if (R[RS_IN.c].U() > 0xFFFFFFFFull || pos >= im.globals.size()) FAULT(FaultKind::InvalidBytecode, "array access outside the globals");
                R[RS_IN.a] = G[pos];
                NEXT();
            }
            OP(StGIdx) {
                if (worker) NEEDS_OWNER();
                uint64_t pos = static_cast<uint64_t>(RS_IN.imm) + R[RS_IN.c].U();
                if (R[RS_IN.c].U() > 0xFFFFFFFFull || pos >= im.globals.size()) FAULT(FaultKind::InvalidBytecode, "array access outside the globals");
                G[pos] = R[RS_IN.a];
                NEXT();
            }
            OP(LdGA) OP(StGA) {
                if (worker) NEEDS_OWNER();
                const uint64_t ix = R[RS_IN.c].U();
                if (ix >= RS_IN.b) FAULT(FaultKind::IndexOutOfRange, "array index " + std::to_string(R[RS_IN.c].I()) + " is out of range (length " + std::to_string(RS_IN.b) + ")");
                const uint64_t pos = static_cast<uint64_t>(RS_IN.imm) + ix;
                if (pos >= im.globals.size()) FAULT(FaultKind::InvalidBytecode, "array access outside the globals");
                if (static_cast<Op>(RS_IN.op) == Op::LdGA) R[RS_IN.a] = G[pos]; else G[pos] = R[RS_IN.a];
                NEXT();
            }
            OP(LdRA) OP(StRA) {
                const uint64_t ix = R[RS_IN.c].U();
                const uint32_t count = static_cast<uint32_t>(RS_IN.imm) & 0xFFFFu;
                if (ix >= count) FAULT(FaultKind::IndexOutOfRange, "array index " + std::to_string(R[RS_IN.c].I()) + " is out of range (length " + std::to_string(count) + ")");
                const uint64_t pos = static_cast<uint64_t>(RS_IN.b) + (static_cast<uint32_t>(RS_IN.imm) >> 16) + ix;
                if (static_cast<uint64_t>(R - ctx.stack.data()) + pos >= ctx.stack.size()) FAULT(FaultKind::InvalidBytecode, "array access outside the stack");
                if (static_cast<Op>(RS_IN.op) == Op::LdRA) R[RS_IN.a] = R[pos]; else R[pos] = R[RS_IN.a];
                NEXT();
            }
            OP(ArrOff) {
                if (worker) NEEDS_OWNER();
                detail::ArrayBuf* ab = im.ArrGet(R[RS_IN.b]);
                if (!ab && R[RS_IN.b].bits != 0) FAULT(FaultKind::InvalidState, "invalid dynamic array handle");
                uint64_t len = ab ? ab->data.size() / ab->stride : 0;
                uint64_t ix = R[RS_IN.c].U();
                if (ix >= len) FAULT(FaultKind::IndexOutOfRange, "array index " + std::to_string(R[RS_IN.c].I()) + " is out of range (length " + std::to_string(len) + ")");
                R[RS_IN.a] = Slot::FromU(ix * static_cast<uint32_t>(RS_IN.imm));
                NEXT();
            }
            OP(ArrLd) OP(ArrSt) {
                if (worker) NEEDS_OWNER();
                detail::ArrayBuf* ab = im.ArrGet(R[RS_IN.b]);
                uint64_t pos = R[RS_IN.c].U() + static_cast<uint64_t>(RS_IN.imm);
                if (!ab || R[RS_IN.c].U() > 0xFFFFFFFFull || RS_IN.imm < 0 || pos >= ab->data.size()) FAULT(FaultKind::InvalidState, "invalid dynamic array access");
                if (static_cast<Op>(RS_IN.op) == Op::ArrLd) R[RS_IN.a] = ab->data[static_cast<size_t>(pos)];
                else ab->data[static_cast<size_t>(pos)] = R[RS_IN.a];
                NEXT();
            }
            OP(ArrGet) OP(ArrPut) {
                if (worker) NEEDS_OWNER();
                detail::ArrayBuf* ab = im.ArrGet(R[RS_IN.b]);
                uint64_t ix = R[RS_IN.c].U();
                if (!ab || ab->stride != 1 || ix >= ab->data.size()) {
                    uint64_t len = ab ? ab->data.size() / ab->stride : 0;
                    if (ab && ab->stride != 1) FAULT(FaultKind::InvalidState, "array element size mismatch");
                    if (!ab && R[RS_IN.b].bits != 0) FAULT(FaultKind::InvalidState, "invalid dynamic array handle");
                    FAULT(FaultKind::IndexOutOfRange, "array index " + std::to_string(R[RS_IN.c].I()) + " is out of range (length " + std::to_string(len) + ")");
                }
                if (static_cast<Op>(RS_IN.op) == Op::ArrGet) R[RS_IN.a] = ab->data[static_cast<size_t>(ix)];
                else ab->data[static_cast<size_t>(ix)] = R[RS_IN.a];
                NEXT();
            }
            OP(ArrLdF) OP(ArrStF) {
                if (worker) NEEDS_OWNER();
                detail::ArrayBuf* ab = im.ArrGet(R[RS_IN.b]);
                const uint32_t stride = static_cast<uint32_t>(RS_IN.imm) >> 16;
                const uint64_t ix = R[RS_IN.c].U();
                const uint64_t pos = ix * stride + (static_cast<uint32_t>(RS_IN.imm) & 0xFFFFu);
                if (!ab || ab->stride != stride || ix > 0xFFFFFFFFull || pos >= ab->data.size()) {
                    if (ab && ab->stride != stride) FAULT(FaultKind::InvalidState, "array element size mismatch");
                    if (!ab && R[RS_IN.b].bits != 0) FAULT(FaultKind::InvalidState, "invalid dynamic array handle");
                    uint64_t len = ab ? ab->data.size() / ab->stride : 0;
                    FAULT(FaultKind::IndexOutOfRange, "array index " + std::to_string(R[RS_IN.c].I()) + " is out of range (length " + std::to_string(len) + ")");
                }
                if (static_cast<Op>(RS_IN.op) == Op::ArrLdF) R[RS_IN.a] = ab->data[static_cast<size_t>(pos)];
                else ab->data[static_cast<size_t>(pos)] = R[RS_IN.a];
                NEXT();
            }
            OP(ArrLdN) OP(ArrStN) {
                if (worker) NEEDS_OWNER();
                detail::ArrayBuf* ab = im.ArrGet(R[RS_IN.b]);
                const uint32_t stride = static_cast<uint32_t>(RS_IN.imm);
                const uint64_t ix = R[RS_IN.c].U();
                const uint64_t pos = ix * stride;
                if (!ab || ab->stride != stride || ix > 0xFFFFFFFFull || pos + stride > ab->data.size()) {
                    if (ab && ab->stride != stride) FAULT(FaultKind::InvalidState, "array element size mismatch");
                    if (!ab && R[RS_IN.b].bits != 0) FAULT(FaultKind::InvalidState, "invalid dynamic array handle");
                    uint64_t len = ab ? ab->data.size() / ab->stride : 0;
                    FAULT(FaultKind::IndexOutOfRange, "array index " + std::to_string(R[RS_IN.c].I()) + " is out of range (length " + std::to_string(len) + ")");
                }
                Slot* el = ab->data.data() + pos;
                Slot* regs = &R[RS_IN.a];
                if (static_cast<Op>(RS_IN.op) == Op::ArrLdN) { for (uint32_t i = 0; i < stride; ++i) regs[i] = el[i]; }
                else { for (uint32_t i = 0; i < stride; ++i) el[i] = regs[i]; }
                NEXT();
            }
            OP(SpanIdx) {
                const uint64_t ix = R[RS_IN.c].U();
                const uint64_t len = R[RS_IN.b + 2].U();
                if (ix >= len) FAULT(FaultKind::IndexOutOfRange, "span index " + std::to_string(R[RS_IN.c].I()) + " is out of range (length " + std::to_string(len) + ")");
                R[RS_IN.a] = Slot::FromU(R[RS_IN.b + 1].U() + ix);
                NEXT();
            }
            OP(SpanFill) {
                if (worker) NEEDS_OWNER();
                const uint64_t first = R[RS_IN.a + 1].U(), len = R[RS_IN.a + 2].U();
                const uint32_t stride = static_cast<uint32_t>(RS_IN.imm);
                if (len > 0) {
                    detail::ArrayBuf* ab = im.ArrGet(R[RS_IN.a]);
                    if (!ab || ab->stride != stride || first + len > ab->data.size() / stride)
                        FAULT(FaultKind::IndexOutOfRange, "the span is outside its array (the array was freed or shrunk)");
                    Slot* p = ab->data.data() + first * stride;
                    for (uint64_t e = 0; e < len; ++e)
                        for (uint32_t k = 0; k < stride; ++k) p[e * stride + k] = R[RS_IN.b + k];
                }
                NEXT();
            }
            OP(SpanCopy) {
                if (worker) NEEDS_OWNER();
                const uint64_t sfirst = R[RS_IN.a + 1].U(), slen = R[RS_IN.a + 2].U();
                const uint64_t dfirst = R[RS_IN.b + 1].U(), dlen = R[RS_IN.b + 2].U();
                const uint32_t stride = static_cast<uint32_t>(RS_IN.imm);
                if (slen > dlen) FAULT(FaultKind::IndexOutOfRange, "CopyTo: the destination span (length " + std::to_string(dlen) + ") is shorter than the source (length " + std::to_string(slen) + ")");
                if (slen > 0) {
                    detail::ArrayBuf* sb = im.ArrGet(R[RS_IN.a]);
                    detail::ArrayBuf* db = im.ArrGet(R[RS_IN.b]);
                    if (!sb || !db || sb->stride != stride || db->stride != stride || sfirst + slen > sb->data.size() / stride || dfirst + slen > db->data.size() / stride)
                        FAULT(FaultKind::IndexOutOfRange, "a span is outside its array (the array was freed or shrunk)");
                    std::memmove(db->data.data() + dfirst * stride, sb->data.data() + sfirst * stride, static_cast<size_t>(slen) * stride * sizeof(Slot));
                }
                NEXT();
            }
            OP(SpanSlice) {
                const int64_t st = R[RS_IN.c].I(), n = R[RS_IN.c + 1].I();
                const uint64_t len = R[RS_IN.b + 2].U();
                if (st < 0 || n < 0 || static_cast<uint64_t>(st) > len || static_cast<uint64_t>(n) > len - static_cast<uint64_t>(st))
                    FAULT(FaultKind::IndexOutOfRange, "slice [" + std::to_string(st) + ", " + std::to_string(st) + " + " + std::to_string(n) + ") is out of range (length " + std::to_string(len) + ")");
                const Slot h = R[RS_IN.b];
                const uint64_t first = R[RS_IN.b + 1].U() + static_cast<uint64_t>(st);
                R[RS_IN.a] = h;
                R[RS_IN.a + 1] = Slot::FromU(first);
                R[RS_IN.a + 2] = Slot::FromU(static_cast<uint64_t>(n));
                NEXT();
            }
            OP(ArrLen) {
                if (worker) NEEDS_OWNER();
                detail::ArrayBuf* ab = im.ArrGet(R[RS_IN.b]);
                if (!ab && R[RS_IN.b].bits != 0) FAULT(FaultKind::InvalidState, "invalid dynamic array handle");
                R[RS_IN.a] = Slot::FromU(ab ? ab->data.size() / ab->stride : 0);
                NEXT();
            }
            OP(ArrCopy) {
                if (worker) NEEDS_OWNER();
                Slot src = R[RS_IN.b];
                detail::ArrayBuf* ab = im.ArrGet(src);
                if (!ab) {
                    if (src.bits != 0) FAULT(FaultKind::InvalidState, "invalid dynamic array handle");
                    R[RS_IN.a] = Slot();
                    NEXT();
                }
                size_t n = ab->data.size();
                uint32_t stride = ab->stride;
                if (n == 0) { R[RS_IN.a] = Slot(); NEXT(); }
                Slot out;
                if (!im.ArrAlloc(stride, n, out, err, ab->noStrings)) FAULT(FaultKind::OutOfMemory, err);
                ab = im.ArrGet(src);            // the heap may have moved
                detail::ArrayBuf* nb = im.ArrGet(out);
                std::copy(ab->data.begin(), ab->data.end(), nb->data.begin());
                R[RS_IN.a] = out;
                NEXT();
            }
            OP(ArrAdd) OP(ArrResize) OP(ArrReserve) {
                if (worker) NEEDS_OWNER();
                const uint32_t stride = static_cast<uint32_t>(RS_IN.imm & detail::kArrStrideMask);
                const bool noStr = (RS_IN.imm & detail::kArrNoStrings) != 0;
                Op aop = static_cast<Op>(RS_IN.op);
                int64_t want = 0;
                if (aop != Op::ArrAdd) {
                    want = R[RS_IN.b].I();
                    if (want < 0) FAULT(FaultKind::InvalidArgument, "invalid array length " + std::to_string(want));
                    if (static_cast<uint64_t>(want) > im.limits.maxArraySlots) FAULT(FaultKind::OutOfMemory, "dynamic array memory limit exceeded");
                }
                detail::ArrayBuf* ab = im.ArrGet(R[RS_IN.a]);
                if (!ab) {
                    if (R[RS_IN.a].bits != 0) FAULT(FaultKind::InvalidState, "invalid dynamic array handle");
                    if (aop == Op::ArrReserve || (aop == Op::ArrResize && want == 0)) NEXT();
                    Slot out;
                    if (!im.ArrAlloc(stride, 0, out, err, noStr)) FAULT(FaultKind::OutOfMemory, err);
                    R[RS_IN.a] = out;
                    ab = im.ArrGet(out);
                }
                if (ab->stride != stride) FAULT(FaultKind::InvalidState, "array element size mismatch");
                if (aop == Op::ArrAdd) {
                    size_t at = ab->data.size();
                    if (!im.ArrGrow(*ab, at + stride, err)) FAULT(FaultKind::OutOfMemory, err);
                    ab = im.ArrGet(R[RS_IN.a]);
                    for (uint32_t i = 0; i < stride; ++i) ab->data[at + i] = R[RS_IN.b + i];
                } else if (aop == Op::ArrResize) {
                    uint64_t slots = static_cast<uint64_t>(want) * stride;
                    if (slots > im.limits.maxArraySlots) FAULT(FaultKind::OutOfMemory, "dynamic array memory limit exceeded");
                    if (!im.ArrGrow(*ab, static_cast<size_t>(slots), err)) FAULT(FaultKind::OutOfMemory, err);
                } else {
                    uint64_t slots = static_cast<uint64_t>(want) * stride;
                    if (slots > im.limits.maxArraySlots) FAULT(FaultKind::OutOfMemory, "dynamic array memory limit exceeded");
                    ab->data.reserve(static_cast<size_t>(slots));
                }
                NEXT();
            }
            OP(ArrRemove) {
                if (worker) NEEDS_OWNER();
                detail::ArrayBuf* ab = im.ArrGet(R[RS_IN.a]);
                if (!ab && R[RS_IN.a].bits != 0) FAULT(FaultKind::InvalidState, "invalid dynamic array handle");
                uint64_t len = ab ? ab->data.size() / ab->stride : 0;
                uint64_t ix = R[RS_IN.b].U();
                if (ix >= len) FAULT(FaultKind::IndexOutOfRange, "array index " + std::to_string(R[RS_IN.b].I()) + " is out of range (length " + std::to_string(len) + ")");
                auto first = ab->data.begin() + static_cast<std::ptrdiff_t>(ix * ab->stride);
                ab->data.erase(first, first + static_cast<std::ptrdiff_t>(ab->stride));
                im.arraySlotsLive -= ab->stride;
                NEXT();
            }
            OP(ArrAlgo) {
                if (worker) NEEDS_OWNER();
                if (!ArrAlgoExec(im, R, RS_IN, fkind, fmsg)) goto do_fault;
                NEXT();
            }
            OP(ArrClear) {
                if (worker) NEEDS_OWNER();
                detail::ArrayBuf* ab = im.ArrGet(R[RS_IN.a]);
                if (!ab && R[RS_IN.a].bits != 0) FAULT(FaultKind::InvalidState, "invalid dynamic array handle");
                if (ab) { im.arraySlotsLive -= ab->data.size(); ab->data.clear(); }
                NEXT();
            }
            OP(ArrFree) {
                if (worker) NEEDS_OWNER();
                size_t ai = im.ArrIndex(R[RS_IN.a]);
                if (ai != SIZE_MAX) im.ReleaseArray(ai);   // a stale or empty handle is simply ignored
                R[RS_IN.a] = Slot();
                NEXT();
            }
            OP(LoadX) {
                if (worker) NEEDS_OWNER();
                const ExternGlobalInfo* ex = im.externs[static_cast<size_t>(RS_IN.imm)];
                if (!ex || !ex->read) FAULT(FaultKind::MissingNative, "extern global is not bound");
                call.failed = false;
                Slot v;
                if (!ex->read(call, v)) FAULT(FaultKind::NativeError, call.error.empty() ? std::string("extern read failed") : call.error);
                R[RS_IN.a] = v;
                NEXT();
            }
            OP(StoreX) {
                if (worker) NEEDS_OWNER();
                const ExternGlobalInfo* ex = im.externs[static_cast<size_t>(RS_IN.imm)];
                if (!ex || !ex->write) FAULT(FaultKind::MissingNative, "extern global is not writable");
                call.failed = false;
                if (!ex->write(call, R[RS_IN.a])) FAULT(FaultKind::NativeError, call.error.empty() ? std::string("extern write failed") : call.error);
                NEXT();
            }
            OP(Jmp) TAKE_JUMP();
            OP(JmpF) if (!R[RS_IN.a].B()) TAKE_JUMP(); NEXT();
            OP(JmpT) if (R[RS_IN.a].B()) TAKE_JUMP(); NEXT();
            OP(Cvt) {
                TypeId s = static_cast<uint32_t>(RS_IN.imm) >> 8, d = static_cast<uint32_t>(RS_IN.imm) & 0xFFu;
                Slot out;
                if (!Convert(s, d, R[RS_IN.b], out)) FAULT(FaultKind::InvalidConversion, "value is not representable as " + M.types.Name(d));
                R[RS_IN.a] = out;
                NEXT();
            }

            RS_FOR_INT(DO_ADD, Add)
            OP(Add_F32) R[RS_IN.a] = Slot::FromF32(R[RS_IN.b].F32() + R[RS_IN.c].F32()); NEXT();
            OP(Add_F64) R[RS_IN.a] = Slot::FromF64(R[RS_IN.b].F64() + R[RS_IN.c].F64()); NEXT();
            RS_FOR_INT(DO_SUB, Sub)
            OP(Sub_F32) R[RS_IN.a] = Slot::FromF32(R[RS_IN.b].F32() - R[RS_IN.c].F32()); NEXT();
            OP(Sub_F64) R[RS_IN.a] = Slot::FromF64(R[RS_IN.b].F64() - R[RS_IN.c].F64()); NEXT();
            RS_FOR_INT(DO_MUL, Mul)
            OP(Mul_F32) R[RS_IN.a] = Slot::FromF32(R[RS_IN.b].F32() * R[RS_IN.c].F32()); NEXT();
            OP(Mul_F64) R[RS_IN.a] = Slot::FromF64(R[RS_IN.b].F64() * R[RS_IN.c].F64()); NEXT();
            RS_FOR_INT(DO_DIV, Div)
            OP(Div_F32) R[RS_IN.a] = Slot::FromF32(R[RS_IN.b].F32() / R[RS_IN.c].F32()); NEXT();
            OP(Div_F64) R[RS_IN.a] = Slot::FromF64(R[RS_IN.b].F64() / R[RS_IN.c].F64()); NEXT();
            RS_FOR_INT(DO_MOD, Mod)
            RS_FOR_INT(DO_NEG, Neg)
            OP(Neg_F32) R[RS_IN.a] = Slot::FromF32(-R[RS_IN.b].F32()); NEXT();
            OP(Neg_F64) R[RS_IN.a] = Slot::FromF64(-R[RS_IN.b].F64()); NEXT();
            RS_FOR_INT(DO_BNOT, BNot)
            RS_FOR_INT(DO_SHL, Shl)
            RS_FOR_INT(DO_SHR, Shr)
            RS_FOR_INT(DO_ADDK, AddK)
            RS_FOR_INT(DO_INCJLT, IncJLt)
            RS_FOR_INT(DO_MULK, MulK)
            RS_FOR_INT(DO_DIVK, DivK)
            RS_FOR_INT(DO_MODK, ModK)
            OP(BAndK) R[RS_IN.a].bits = R[RS_IN.b].bits & static_cast<uint64_t>(static_cast<int64_t>(RS_IN.imm)); NEXT();
            OP(BOrK) R[RS_IN.a].bits = R[RS_IN.b].bits | static_cast<uint64_t>(static_cast<int64_t>(RS_IN.imm)); NEXT();
            OP(BXorK) R[RS_IN.a].bits = R[RS_IN.b].bits ^ static_cast<uint64_t>(static_cast<int64_t>(RS_IN.imm)); NEXT();
            OP(FAddK) R[RS_IN.a] = Slot::FromF32(R[RS_IN.b].F32() + KF32()); NEXT();
            OP(FSubK) R[RS_IN.a] = Slot::FromF32(R[RS_IN.b].F32() - KF32()); NEXT();
            OP(FMulK) R[RS_IN.a] = Slot::FromF32(R[RS_IN.b].F32() * KF32()); NEXT();
            OP(FDivK) R[RS_IN.a] = Slot::FromF32(R[RS_IN.b].F32() / KF32()); NEXT();
            OP(JEqK) if (static_cast<int64_t>(R[RS_IN.a].bits) == static_cast<int64_t>(KCONST())) TAKE_JUMP(); NEXT();
            OP(JNeK) if (static_cast<int64_t>(R[RS_IN.a].bits) != static_cast<int64_t>(KCONST())) TAKE_JUMP(); NEXT();
            OP(JLtKS) if (R[RS_IN.a].I() < KCONST()) TAKE_JUMP(); NEXT();
            OP(JLeKS) if (R[RS_IN.a].I() <= KCONST()) TAKE_JUMP(); NEXT();
            OP(JGtKS) if (R[RS_IN.a].I() > KCONST()) TAKE_JUMP(); NEXT();
            OP(JGeKS) if (R[RS_IN.a].I() >= KCONST()) TAKE_JUMP(); NEXT();
            OP(JLtKU) if (R[RS_IN.a].U() < static_cast<uint64_t>(static_cast<uint32_t>(KCONST()))) TAKE_JUMP(); NEXT();
            OP(JLeKU) if (R[RS_IN.a].U() <= static_cast<uint64_t>(static_cast<uint32_t>(KCONST()))) TAKE_JUMP(); NEXT();
            OP(JGtKU) if (R[RS_IN.a].U() > static_cast<uint64_t>(static_cast<uint32_t>(KCONST()))) TAKE_JUMP(); NEXT();
            OP(JGeKU) if (R[RS_IN.a].U() >= static_cast<uint64_t>(static_cast<uint32_t>(KCONST()))) TAKE_JUMP(); NEXT();
            OP(FJLtK) if (R[RS_IN.a].F32() < KF32C()) TAKE_JUMP(); NEXT();
            OP(FJLeK) if (R[RS_IN.a].F32() <= KF32C()) TAKE_JUMP(); NEXT();
            OP(FJGtK) if (R[RS_IN.a].F32() > KF32C()) TAKE_JUMP(); NEXT();
            OP(FJGeK) if (R[RS_IN.a].F32() >= KF32C()) TAKE_JUMP(); NEXT();
            OP(FJNLtK) if (!(R[RS_IN.a].F32() < KF32C())) TAKE_JUMP(); NEXT();
            OP(FJNLeK) if (!(R[RS_IN.a].F32() <= KF32C())) TAKE_JUMP(); NEXT();
            OP(FJNGtK) if (!(R[RS_IN.a].F32() > KF32C())) TAKE_JUMP(); NEXT();
            OP(FJNGeK) if (!(R[RS_IN.a].F32() >= KF32C())) TAKE_JUMP(); NEXT();

            RS_CASES_INT(Eq) R[RS_IN.a] = Slot::FromB(R[RS_IN.b].bits == R[RS_IN.c].bits); NEXT();
            OP(Eq_F32) R[RS_IN.a] = Slot::FromB(R[RS_IN.b].F32() == R[RS_IN.c].F32()); NEXT();
            OP(Eq_F64) R[RS_IN.a] = Slot::FromB(R[RS_IN.b].F64() == R[RS_IN.c].F64()); NEXT();
            RS_CASES_INT(Ne) R[RS_IN.a] = Slot::FromB(R[RS_IN.b].bits != R[RS_IN.c].bits); NEXT();
            OP(Ne_F32) R[RS_IN.a] = Slot::FromB(R[RS_IN.b].F32() != R[RS_IN.c].F32()); NEXT();
            OP(Ne_F64) R[RS_IN.a] = Slot::FromB(R[RS_IN.b].F64() != R[RS_IN.c].F64()); NEXT();
            RS_CASES_SINT(Lt) R[RS_IN.a] = Slot::FromB(R[RS_IN.b].I() < R[RS_IN.c].I()); NEXT();
            RS_CASES_UINT(Lt) R[RS_IN.a] = Slot::FromB(R[RS_IN.b].U() < R[RS_IN.c].U()); NEXT();
            OP(Lt_F32) R[RS_IN.a] = Slot::FromB(R[RS_IN.b].F32() < R[RS_IN.c].F32()); NEXT();
            OP(Lt_F64) R[RS_IN.a] = Slot::FromB(R[RS_IN.b].F64() < R[RS_IN.c].F64()); NEXT();
            RS_CASES_SINT(Le) R[RS_IN.a] = Slot::FromB(R[RS_IN.b].I() <= R[RS_IN.c].I()); NEXT();
            RS_CASES_UINT(Le) R[RS_IN.a] = Slot::FromB(R[RS_IN.b].U() <= R[RS_IN.c].U()); NEXT();
            OP(Le_F32) R[RS_IN.a] = Slot::FromB(R[RS_IN.b].F32() <= R[RS_IN.c].F32()); NEXT();
            OP(Le_F64) R[RS_IN.a] = Slot::FromB(R[RS_IN.b].F64() <= R[RS_IN.c].F64()); NEXT();

            // fused compare-and-branch
            RS_CASES_INT(JEq) if (R[RS_IN.a].bits == R[RS_IN.b].bits) TAKE_JUMP(); NEXT();
            OP(JEq_F32) if (R[RS_IN.a].F32() == R[RS_IN.b].F32()) TAKE_JUMP(); NEXT();
            OP(JEq_F64) if (R[RS_IN.a].F64() == R[RS_IN.b].F64()) TAKE_JUMP(); NEXT();
            RS_CASES_INT(JNe) if (R[RS_IN.a].bits != R[RS_IN.b].bits) TAKE_JUMP(); NEXT();
            OP(JNe_F32) if (R[RS_IN.a].F32() != R[RS_IN.b].F32()) TAKE_JUMP(); NEXT();
            OP(JNe_F64) if (R[RS_IN.a].F64() != R[RS_IN.b].F64()) TAKE_JUMP(); NEXT();
            RS_CASES_SINT(JLt) if (R[RS_IN.a].I() < R[RS_IN.b].I()) TAKE_JUMP(); NEXT();
            RS_CASES_UINT(JLt) if (R[RS_IN.a].U() < R[RS_IN.b].U()) TAKE_JUMP(); NEXT();
            OP(JLt_F32) if (R[RS_IN.a].F32() < R[RS_IN.b].F32()) TAKE_JUMP(); NEXT();
            OP(JLt_F64) if (R[RS_IN.a].F64() < R[RS_IN.b].F64()) TAKE_JUMP(); NEXT();
            RS_CASES_SINT(JLe) if (R[RS_IN.a].I() <= R[RS_IN.b].I()) TAKE_JUMP(); NEXT();
            RS_CASES_UINT(JLe) if (R[RS_IN.a].U() <= R[RS_IN.b].U()) TAKE_JUMP(); NEXT();
            OP(JLe_F32) if (R[RS_IN.a].F32() <= R[RS_IN.b].F32()) TAKE_JUMP(); NEXT();
            OP(JLe_F64) if (R[RS_IN.a].F64() <= R[RS_IN.b].F64()) TAKE_JUMP(); NEXT();
            RS_CASES_SINT(JNLt) if (!(R[RS_IN.a].I() < R[RS_IN.b].I())) TAKE_JUMP(); NEXT();
            RS_CASES_UINT(JNLt) if (!(R[RS_IN.a].U() < R[RS_IN.b].U())) TAKE_JUMP(); NEXT();
            OP(JNLt_F32) if (!(R[RS_IN.a].F32() < R[RS_IN.b].F32())) TAKE_JUMP(); NEXT();
            OP(JNLt_F64) if (!(R[RS_IN.a].F64() < R[RS_IN.b].F64())) TAKE_JUMP(); NEXT();
            RS_CASES_SINT(JNLe) if (!(R[RS_IN.a].I() <= R[RS_IN.b].I())) TAKE_JUMP(); NEXT();
            RS_CASES_UINT(JNLe) if (!(R[RS_IN.a].U() <= R[RS_IN.b].U())) TAKE_JUMP(); NEXT();
            OP(JNLe_F32) if (!(R[RS_IN.a].F32() <= R[RS_IN.b].F32())) TAKE_JUMP(); NEXT();
            OP(JNLe_F64) if (!(R[RS_IN.a].F64() <= R[RS_IN.b].F64())) TAKE_JUMP(); NEXT();

            OP(BAnd) R[RS_IN.a].bits = R[RS_IN.b].bits & R[RS_IN.c].bits; NEXT();
            OP(BOr) R[RS_IN.a].bits = R[RS_IN.b].bits | R[RS_IN.c].bits; NEXT();
            OP(BXor) R[RS_IN.a].bits = R[RS_IN.b].bits ^ R[RS_IN.c].bits; NEXT();
            OP(Not) R[RS_IN.a] = Slot::FromB(!R[RS_IN.b].B()); NEXT();

            OP(Concat) {
                if (worker) NEEDS_OWNER();
                if (im.strGcWanted) im.CollectStrings();      // safe point: both operands are in registers
                std::string_view a = im.Str(R[RS_IN.b]), b = im.Str(R[RS_IN.c]);
                if (a.size() + b.size() > im.limits.maxStringBytes) FAULT(FaultKind::OutOfMemory, "string exceeds the maximum string size");
                joined.clear();
                joined.reserve(a.size() + b.size());
                joined.append(a);
                joined.append(b);
                Slot out;
                if (!im.Intern(joined, out)) {
                    im.CollectStrings();                      // pool full: reclaim garbage once and retry
                    if (!im.Intern(joined, out)) FAULT(FaultKind::OutOfMemory, "dynamic string limit exceeded");
                }
                R[RS_IN.a] = out;
                NEXT();
            }
            OP(ConcatN) {
                if (worker) NEEDS_OWNER();
                if (im.strGcWanted) im.CollectStrings();      // safe point: every operand is in a register
                const uint32_t n_ = RS_IN.c;
                size_t total = 0;
                for (uint32_t i_ = 0; i_ < n_; ++i_) total += im.Str(R[RS_IN.b + i_]).size();
                if (total > im.limits.maxStringBytes) FAULT(FaultKind::OutOfMemory, "string exceeds the maximum string size");
                joined.clear();
                joined.reserve(total);
                for (uint32_t i_ = 0; i_ < n_; ++i_) joined.append(im.Str(R[RS_IN.b + i_]));
                Slot out;
                if (!im.Intern(joined, out)) {
                    im.CollectStrings();
                    if (!im.Intern(joined, out)) FAULT(FaultKind::OutOfMemory, "dynamic string limit exceeded");
                }
                R[RS_IN.a] = out;
                NEXT();
            }
            OP(EqStr) R[RS_IN.a] = Slot::FromB(R[RS_IN.b].bits == R[RS_IN.c].bits || im.Str(R[RS_IN.b]) == im.Str(R[RS_IN.c])); NEXT();
            OP(NeStr) R[RS_IN.a] = Slot::FromB(!(R[RS_IN.b].bits == R[RS_IN.c].bits || im.Str(R[RS_IN.b]) == im.Str(R[RS_IN.c]))); NEXT();

            OP(Call) {
                if (--fuel < 0) { fuel = 0; FAULT(FaultKind::BudgetExceeded, "execution budget exceeded (runaway recursion?)"); }
                const FunctionInfo& callee = funcs[RS_IN.imm];
                if (ctx.frames.size() >= im.limits.maxCallDepth) FAULT(FaultKind::CallDepth, "maximum call depth exceeded");
                const uint32_t base = fr->base + RS_IN.a;
                const size_t need = static_cast<size_t>(base) + callee.numRegs;
                if (need > ctx.stack.size()) {
                    if (need > im.limits.maxStackSlots) FAULT(FaultKind::StackOverflow, "script stack limit exceeded");
                    size_t grown = std::min<size_t>(std::max<size_t>(ctx.stack.size() * 2, need), im.limits.maxStackSlots);
                    ctx.stack.resize(std::max(grown, need));
                }
                fr->pc = PC() + 1;
                Frame nf;
                nf.func = static_cast<uint32_t>(RS_IN.imm);
                nf.pc = callee.codeStart;
                nf.base = base;
                ctx.frames.push_back(nf);
                fr = &ctx.frames.back();
                R = ctx.stack.data() + base;
                ip = code + callee.codeStart;
                JUMP_DISPATCH();
            }
            OP(CallN) {
                const NativeFunction* nf = im.natives[static_cast<size_t>(RS_IN.imm)];
                if (!nf) FAULT(FaultKind::MissingNative, "native function '" + M.natives[static_cast<size_t>(RS_IN.imm)].name + "' is not bound");
                if (worker && nf->info.domain != ThreadDomain::Any) NEEDS_OWNER();
                call.failed = false;
                call.failKind = FaultKind::NativeError;
                Slot* args = R + RS_IN.a;
                fr->pc = PC();
                if (!nf->thunk(nf->fn, call, args, args))
                    FAULT(call.failKind, call.error.empty() ? "native '" + nf->name + "' failed" : call.error);
                if (!worker && im.strGcWanted) im.CollectStrings();   // safe point: the result is in a register
                NEXT();
            }
            OP(Ret) {
                Slot v = R[RS_IN.a];
                R[0] = v;
                ctx.frames.pop_back();
                if (ctx.frames.empty()) { ctx.ret = v; ctx.fuel = fuel; return RunStatus::Completed; }
                fr = &ctx.frames.back();
                ip = code + fr->pc;
                R = ctx.stack.data() + fr->base;
                JUMP_DISPATCH();
            }
            OP(RetN) {
                // struct return: copy `b` slots from register a down to register 0 (a >= 0, ascending copy is safe)
                for (uint32_t i = 0; i < RS_IN.b; ++i) R[i] = R[RS_IN.a + i];
                ctx.frames.pop_back();
                if (ctx.frames.empty()) { ctx.ret = R[0]; ctx.fuel = fuel; return RunStatus::Completed; }
                fr = &ctx.frames.back();
                ip = code + fr->pc;
                R = ctx.stack.data() + fr->base;
                JUMP_DISPATCH();
            }
            OP(RetV) {
                ctx.frames.pop_back();
                if (ctx.frames.empty()) { ctx.ret = Slot(); ctx.fuel = fuel; return RunStatus::Completed; }
                fr = &ctx.frames.back();
                ip = code + fr->pc;
                R = ctx.stack.data() + fr->base;
                JUMP_DISPATCH();
            }

            OP(Spawn) {
                if (worker) NEEDS_OWNER();
                TaskId child = 0;
                fr->pc = PC();
                if (!im.CreateTask(static_cast<uint32_t>(RS_IN.imm), R + RS_IN.b, ctx.taskId, child, err, RS_IN.c != 0)) FAULT(FaultKind::TaskLimit, err);
                R[RS_IN.a] = Slot::FromU(child);
                NEXT();
            }
            OP(StartNative) {
                if (worker) NEEDS_OWNER();
                TaskId opTask = 0;
                fr->pc = PC();
                if (!im.StartNativeOp(RS_IN.imm, R + RS_IN.b, ctx.taskId, opTask, err, RS_IN.c != 0))
                    FAULT(err.rfind("task limit", 0) == 0 ? FaultKind::TaskLimit : FaultKind::NativeError, err);
                R[RS_IN.a] = Slot::FromU(opTask);
                NEXT();
            }
            OP(AwaitTime) {
                if (ctx.frames.size() != 1) FAULT(FaultKind::InvalidState, "suspension outside the coroutine's own frame");
                double secs = R[RS_IN.b].F64();
                if (secs != secs) FAULT(FaultKind::InvalidArgument, "WaitSeconds called with NaN");
                if (secs < 0) secs = 0;
                ctx.susp.kind = WaitKind::Timer;
                ctx.susp.amount = secs;
                ctx.susp.awaited = 0;
                ctx.susp.resume = RS_IN.c;
                fr->pc = PC() + 1;
                ctx.fuel = fuel;
                return RunStatus::Suspended;
            }
            OP(AwaitFrames) {
                if (ctx.frames.size() != 1) FAULT(FaultKind::InvalidState, "suspension outside the coroutine's own frame");
                int64_t n = R[RS_IN.b].I();
                if (n < 0) n = 0;
                ctx.susp.kind = WaitKind::Frames;
                ctx.susp.amount = static_cast<double>(n);
                ctx.susp.awaited = 0;
                ctx.susp.resume = RS_IN.c;
                fr->pc = PC() + 1;
                ctx.fuel = fuel;
                return RunStatus::Suspended;
            }
            OP(AwaitTask) {
                if (ctx.frames.size() != 1) FAULT(FaultKind::InvalidState, "suspension outside the coroutine's own frame");
                ctx.susp.kind = WaitKind::Task;
                ctx.susp.amount = 0;
                ctx.susp.awaited = R[RS_IN.b].U();
                ctx.susp.resume = RS_IN.c;
                fr->pc = PC() + 1;
                ctx.fuel = fuel;
                return RunStatus::Suspended;
            }
            OP(AwaitCall) {
                if (worker) NEEDS_OWNER();
                if (ctx.frames.size() != 1) FAULT(FaultKind::InvalidState, "suspension outside the coroutine's own frame");
                TaskId child = 0;
                fr->pc = PC();
                if (!im.CreateTask(static_cast<uint32_t>(RS_IN.imm), R + RS_IN.b, ctx.taskId, child, err, true)) FAULT(FaultKind::TaskLimit, err);
                ctx.susp.kind = WaitKind::Task;
                ctx.susp.amount = 0;
                ctx.susp.awaited = child;
                ctx.susp.resume = RS_IN.c;
                fr->pc = PC() + 1;
                ctx.fuel = fuel;
                return RunStatus::Suspended;
            }

            OP(AwaitAny) {
                if (ctx.frames.size() != 1) FAULT(FaultKind::InvalidState, "suspension outside the coroutine's own frame");
                ctx.susp.kind = WaitKind::Any;
                ctx.susp.amount = 0;
                ctx.susp.awaited = 0;
                ctx.susp.resume = RS_IN.c;
                fr->pc = PC() + 1;
                ctx.fuel = fuel;
                return RunStatus::Suspended;
            }
            OP(CancelAll) {
                if (worker) NEEDS_OWNER();
                fr->pc = PC();
                const int64_t keep = R[RS_IN.c].I();
                for (uint32_t i = 0; i < RS_IN.b; ++i)
                    if (static_cast<int64_t>(i) != keep) detail::CancelTaskById(inst, R[RS_IN.a + i].U());
                NEXT();
            }

            OP(DeferPush) {
                DeferRec d;
                d.frame = static_cast<uint32_t>(ctx.frames.size() - 1);
                d.cleanup = static_cast<uint32_t>(RS_IN.imm);
                ctx.defers.push_back(d);
                NEXT();
            }
            OP(DeferRun) {
                if (ctx.defers.empty() || ctx.defers.back().frame + 1 != ctx.frames.size()) FAULT(FaultKind::InvalidState, "cleanup stack mismatch");
                DeferRec d = ctx.defers.back();
                ctx.defers.pop_back();
                ctx.cleanupRet.push_back(PC() + 1);
                ip = code + funcs[fr->func].cleanups[d.cleanup].pc;
                JUMP_DISPATCH();
            }
            OP(DeferEnd) {
                if (ctx.cleanupRet.empty()) FAULT(FaultKind::InvalidState, "cleanup return stack is empty");
                uint32_t ret = ctx.cleanupRet.back();
                ctx.cleanupRet.pop_back();
                if (ret == 0xFFFFFFFFu) { fr->pc = PC(); ctx.fuel = fuel; return RunStatus::Completed; }
                ip = code + ret;
                JUMP_DISPATCH();
            }
            OP(Trap) FAULT(FaultKind::Trap, M.strings[static_cast<size_t>(RS_IN.imm)]);

// END HANDLERS
#if RS_THREADED
        L_invalid: FAULT(FaultKind::InvalidBytecode, "invalid opcode " + std::to_string(ip->op));
    }
#else
            default: FAULT(FaultKind::InvalidBytecode, "invalid opcode " + std::to_string(in.op));
        }
        ++ip;
    }
#endif

do_fault:
    ctx.fault = MakeFault(M, ctx, fkind, fmsg, PC());
    fr->pc = PC();
    ctx.fuel = fuel;
    return RunStatus::Faulted;
}
#if RS_THREADED
#undef in
#pragma GCC diagnostic pop
#endif

}  // namespace detail
}  // namespace rscript

#ifdef RSCRIPT_OPSTATS
namespace rscript {
// Profiling aid (build with -DRSCRIPT_OPSTATS): dynamic bytecode op counts since the last reset.
void RsOpStatsReset() { std::fill(std::begin(detail::g_opCounts), std::end(detail::g_opCounts), 0); }
void RsOpStatsDump(double units) {
    std::vector<std::pair<uint64_t, uint16_t>> v;
    uint64_t total = 0;
    for (uint32_t i = 0; i < 65536; ++i) if (detail::g_opCounts[i]) { v.push_back({detail::g_opCounts[i], static_cast<uint16_t>(i)}); total += detail::g_opCounts[i]; }
    std::sort(v.rbegin(), v.rend());
    std::printf("   total %llu ops, %.2f ops/unit\n", static_cast<unsigned long long>(total), static_cast<double>(total) / units);
    for (size_t i = 0; i < v.size() && i < 12; ++i)
        std::printf("   %-12s %6.2f/unit %5.1f%%\n", OpName(static_cast<Op>(v[i].second)), static_cast<double>(v[i].first) / units, 100.0 * static_cast<double>(v[i].first) / static_cast<double>(total));
}
}  // namespace rscript
#endif
