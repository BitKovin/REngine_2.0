// rscript_aot_rt.h - what generated Native AOT code and the interpreter share: the checked arithmetic, the register/instruction helpers, and the
// services native function bodies call. Generated files include this header FIRST (it needs rscript.h's internal section, RSCRIPT_INTERNAL).
#pragma once

#ifndef RSCRIPT_INTERNAL
#define RSCRIPT_INTERNAL
#endif
#include "rscript.h"
#ifndef RSCRIPT_INTERNAL_INCLUDED
#error "rscript_aot_rt.h needs the internal part of rscript.h: include rscript_aot_rt.h before rscript.h (or define RSCRIPT_INTERNAL first)"
#endif
#include "rscript_aot.h"

#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <type_traits>
#include <utility>

namespace rscript {
namespace detail {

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

inline int BitsOfKind(TypeId t) { return 8 << ((t - tid::I8) & 3u); }

// Checked numeric conversion between the numeric type ids (I8..F64). Returns false when the value is not
// representable in the destination (including NaN to integer).
inline bool Convert(TypeId s, TypeId d, Slot in, Slot& out) {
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


inline float BitsToF32(uint32_t u) { float f; std::memcpy(&f, &u, sizeof f); return f; }

// Native AOT functions recurse on the C++ stack (a native function calls its native callees directly): bounded, deeper calls are interpreted.
// Lower it (build the library and the generated files with the same value) when scripts run on very small stacks.
#ifndef RSCRIPT_AOT_MAX_NATIVE_DEPTH
#define RSCRIPT_AOT_MAX_NATIVE_DEPTH 256
#endif
constexpr uint32_t kMaxNativeDepth = RSCRIPT_AOT_MAX_NATIVE_DEPTH;

}  // namespace detail
}  // namespace rscript

// The operation handlers shared by the interpreter (rscript_vm_loop.inc) and generated code. They expect `R` (the frame's registers), `in` (the
// instruction: a reference in the interpreter, a constant in generated code) and FAULT(kind, message) to be in scope.
using ::rscript::detail::IntOps;
using ::rscript::detail::BitsToF32;
#define DO_ADD(T) { T r_; if (IntOps<T>::Add(IntOps<T>::Load(R[in.b]), IntOps<T>::Load(R[in.c]), r_)) FAULT(FaultKind::IntegerOverflow, "integer overflow in addition"); R[in.a] = IntOps<T>::Store(r_); }
#define DO_SUB(T) { T r_; if (IntOps<T>::Sub(IntOps<T>::Load(R[in.b]), IntOps<T>::Load(R[in.c]), r_)) FAULT(FaultKind::IntegerOverflow, "integer overflow in subtraction"); R[in.a] = IntOps<T>::Store(r_); }
#define DO_MUL(T) { T r_; if (IntOps<T>::Mul(IntOps<T>::Load(R[in.b]), IntOps<T>::Load(R[in.c]), r_)) FAULT(FaultKind::IntegerOverflow, "integer overflow in multiplication"); R[in.a] = IntOps<T>::Store(r_); }
#define DO_DIV(T) { T x_ = IntOps<T>::Load(R[in.b]), y_ = IntOps<T>::Load(R[in.c]); if (y_ == 0) FAULT(FaultKind::DivideByZero, "integer division by zero"); T r_; if (IntOps<T>::Div(x_, y_, r_)) FAULT(FaultKind::IntegerOverflow, "integer overflow in division"); R[in.a] = IntOps<T>::Store(r_); }
#define DO_MOD(T) { T x_ = IntOps<T>::Load(R[in.b]), y_ = IntOps<T>::Load(R[in.c]); if (y_ == 0) FAULT(FaultKind::DivideByZero, "integer remainder by zero"); R[in.a] = IntOps<T>::Store(IntOps<T>::Mod(x_, y_)); }
#define DO_NEG(T) { T r_; if (IntOps<T>::Neg(IntOps<T>::Load(R[in.b]), r_)) FAULT(FaultKind::IntegerOverflow, "integer overflow in negation"); R[in.a] = IntOps<T>::Store(r_); }
#define DO_BNOT(T) { R[in.a] = IntOps<T>::Store(IntOps<T>::BNot(IntOps<T>::Load(R[in.b]))); }
#define DO_SHL(T) { int64_t c_ = R[in.c].I(); if (c_ < 0 || c_ >= IntOps<T>::kBits) FAULT(FaultKind::InvalidShift, "shift count out of range"); R[in.a] = IntOps<T>::Store(IntOps<T>::Shl(IntOps<T>::Load(R[in.b]), static_cast<int>(c_))); }
#define DO_SHR(T) { int64_t c_ = R[in.c].I(); if (c_ < 0 || c_ >= IntOps<T>::kBits) FAULT(FaultKind::InvalidShift, "shift count out of range"); R[in.a] = IntOps<T>::Store(IntOps<T>::Shr(IntOps<T>::Load(R[in.b]), static_cast<int>(c_))); }
#define DO_MULK(T) { T r_; if (IntOps<T>::Mul(IntOps<T>::Load(R[in.b]), static_cast<T>(in.imm), r_)) FAULT(FaultKind::IntegerOverflow, "integer overflow in multiplication"); R[in.a] = IntOps<T>::Store(r_); }
#define DO_DIVK(T) { R[in.a] = IntOps<T>::Store(static_cast<T>(IntOps<T>::Load(R[in.b]) / static_cast<T>(in.imm))); }
#define DO_MODK(T) { R[in.a] = IntOps<T>::Store(static_cast<T>(IntOps<T>::Load(R[in.b]) % static_cast<T>(in.imm))); }
#define KCONST() static_cast<int32_t>(static_cast<uint32_t>(in.b) | (static_cast<uint32_t>(in.c) << 16))
#define KF32C() BitsToF32(static_cast<uint32_t>(KCONST()))
#define KF32() BitsToF32(static_cast<uint32_t>(in.imm))
#define DO_ADDK(T) { T r_; if (IntOps<T>::AddK(IntOps<T>::Load(R[in.b]), in.imm, r_)) FAULT(FaultKind::IntegerOverflow, "integer overflow"); R[in.a] = IntOps<T>::Store(r_); }

// ---- compiler portability ------------------------------------------------------------------------------------------------------------------
#if defined(_MSC_VER) && !defined(__clang__)
#define RS_AOT_INLINE __forceinline
#define RS_AOT_NOINLINE __declspec(noinline)
#define RS_AOT_COLD __declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
#define RS_AOT_INLINE inline __attribute__((always_inline))
#define RS_AOT_NOINLINE __attribute__((noinline))
#define RS_AOT_COLD __attribute__((cold, noinline))
#else
#define RS_AOT_INLINE inline
#define RS_AOT_NOINLINE
#define RS_AOT_COLD
#endif

namespace rscript::aot {

// Everything a native function needs about the running thread of script. Built by the interpreter when it enters native code and passed
// down through native calls; the references point at the interpreter loop's own scratch state.
struct Env {
    Instance& inst;
    Instance::Impl& im;
    const Module& M;
    ::rscript::detail::ExecContext& ctx;
    Slot* G;                             // the instance's globals
    bool worker;                         // running on a worker thread (only functions without owner-only operations run natively there)
    NativeCall& call;                    // handler scratch (see StepInstruction)
    FaultKind& fkind;
    std::string& fmsg;
    std::string& err;
    std::string& joined;
    const NativeFunction* const* nat;    // bound natives, parallel to Module::natives
    Slot* S = nullptr;                   // ctx.stack.data(): refreshed whenever the stack grows
    size_t stackSlots = 0;               // ctx.stack.size()
    int64_t outFuel = 0;                 // budget left when a function left with a fault
    RunStatus status = RunStatus::Completed;
    uint32_t depthTop = 0;               // script call depth, and number of nested native functions, at which `d` (native calls left) is 0
    uint32_t nativeTop = 0;
    uint32_t sp = 0;                     // first free slot of the script stack (functions that keep values there: see EnterFrame)
};

// ---- how generated functions signal a fault ------------------------------------------------------------------------------------------------
// A generated function takes the budget (`fuel`, ticks left) as a parameter and returns it with its result, so it stays in a CPU register.
// A negative budget means "left with a fault": the fault is in ctx.fault, and every caller returns at once after adding itself to the script
// call stack (Unwind). kLeft is that value.
constexpr int64_t kLeft = std::numeric_limits<int64_t>::min();

// All of these return kLeft. `pc` is the instruction the fault belongs to (the script file, line and function follow from it).
enum class Why : uint32_t { Add, Sub, Mul, Div, Neg, AddK, Counter, DivZero, ModZero, Shift, StackLimit, OutsideStack, OutsideGlobals, RanOff };
RS_AOT_COLD int64_t FaultAt(Env& e, uint32_t pc, int64_t fuel, Why why);
RS_AOT_COLD int64_t FaultAtS(Env& e, uint32_t pc, int64_t fuel, FaultKind kind, const std::string& message);
RS_AOT_COLD int64_t FaultPending(Env& e, uint32_t pc, int64_t fuel);                             // kind and message are in e.fkind / e.fmsg
RS_AOT_COLD int64_t FaultBudget(Env& e, uint32_t pc, bool call);                                 // loop or call without budget left
RS_AOT_COLD int64_t FaultIndex(Env& e, uint32_t pc, int64_t fuel, uint64_t index, uint64_t length, const char* what);
RS_AOT_COLD int64_t FaultArray(Env& e, uint32_t pc, int64_t fuel, uint64_t handle, uint64_t index, uint32_t stride);   // a failed element access
RS_AOT_COLD int64_t FaultConvert(Env& e, uint32_t pc, int64_t fuel, TypeId to);
RS_AOT_COLD int64_t FaultNative(Env& e, uint32_t pc, int64_t fuel, uint32_t native);             // a native reported a failure through NativeCall
RS_AOT_COLD int64_t FaultTrap(Env& e, uint32_t pc, int64_t fuel, uint32_t string);
RS_AOT_COLD int64_t Unwind(Env& e, uint32_t callPc);

// ---- services that are not worth inlining (rscript_aot_rt.cpp) --------------------------------------------------------------------------------
// Runs the instruction at `pc` with the interpreter's own handler on the registers at `base` (the generated code stored its operands there and
// loads the results back). `frame` = the running function has a frame of its own in ctx.frames (coroutines). Returns the budget, or kLeft.
// A suspension returns kLeft too, with e.status == Suspended.
int64_t StepAt(Env& e, uint32_t pc, uint32_t base, int64_t fuel, bool frame);
// A call that cannot be a direct C++ call: the callee is interpreted (it has `defer` cleanups), or the native call depth is used up. The
// callee runs in a context of its own; also raises the call-depth fault. Returns the budget, or kLeft (the caller unwinds).
int64_t CallOut(Env& e, uint32_t callee, uint32_t callPc, int64_t fuel, int32_t d, const Slot* args, uint32_t nargs, Slot* rets, uint32_t nrets);
bool GrowStack(Env& e, size_t need);   // false: the script stack limit
bool ArrayAdd(Env& e, Slot* handle, const Slot* value, int32_t strideFlags);        // these return false with the fault in e.fkind / e.fmsg
bool ArrayResize(Env& e, Slot* handle, int64_t length, int32_t strideFlags);
bool ArrayReserve(Env& e, uint64_t handle, int64_t capacity, int32_t strideFlags);
bool ArrayRemoveAt(Env& e, uint64_t handle, uint64_t index);
bool ArrayAlgo(Env& e, uint32_t pc, uint32_t base);                         // Op::ArrAlgo: the operands are in the frame at `base`
bool ReadExtern(Env& e, uint32_t index, uint64_t& out);
bool WriteExtern(Env& e, uint32_t index, uint64_t value);
bool ArrayClear(Env& e, uint64_t handle);
bool ArrayCopy(Env& e, uint64_t handle, uint64_t& out);
void ArrayFree(Env& e, uint64_t handle);
bool ArrayLength(Env& e, uint64_t handle, uint64_t& out);                   // any element size; false: not an array handle
// One part of a concatenation: a string handle, or a number that is written the way ToString writes it.
struct Text {
    enum Kind : uint8_t { String, Int, UInt, Real, Flag } kind;
    uint64_t bits;
    explicit Text(int64_t v) : kind(Int), bits(static_cast<uint64_t>(v)) {}
    explicit Text(uint64_t v) : kind(UInt), bits(v) {}
    explicit Text(double v) : kind(Real), bits(std::bit_cast<uint64_t>(v)) {}
    explicit Text(bool v) : kind(Flag), bits(v) {}
    static Text Of(uint64_t handle) { Text t(handle); t.kind = String; return t; }
};
bool Concat(Env& e, uint64_t& out, const Slot* parts, uint32_t count);
bool Concat(Env& e, uint64_t& out, const Text* parts, uint32_t count);
bool StringEqualSlow(const Env& e, uint64_t a, uint64_t b);
bool ToString(Env& e, uint64_t& out, int64_t v);                            // the ToString natives
bool ToString(Env& e, uint64_t& out, uint64_t v);
bool ToString(Env& e, uint64_t& out, double v);
bool ToString(Env& e, uint64_t& out, bool v);

// ---- the bridge between the interpreter's calling convention and generated functions ---------------------------------------------------------
// Enter: a frame for the function is on top of ctx.frames. Leave / Done: what the generated entry function returns to the interpreter.
struct Entry {
    uint32_t base;
    int32_t depth;
    int64_t fuel;
    explicit Entry(Env& e) {
        ::rscript::detail::ExecContext& ctx = e.ctx;
        base = ctx.frames.back().base;
        fuel = ctx.fuel;
        const uint32_t used = static_cast<uint32_t>(ctx.frames.size()) + ctx.depthBias;
        const uint32_t byLimit = e.im.limits.maxCallDepth > used ? e.im.limits.maxCallDepth - used : 0u;
        const uint32_t byStack = ::rscript::detail::kMaxNativeDepth > ctx.nativeDepth ? ::rscript::detail::kMaxNativeDepth - ctx.nativeDepth : 0u;
        depth = static_cast<int32_t>(byLimit < byStack ? byLimit : byStack);
        e.depthTop = used + static_cast<uint32_t>(depth);
        e.nativeTop = ctx.nativeDepth + static_cast<uint32_t>(depth);
        e.S = ctx.stack.data();
        e.stackSlots = ctx.stack.size();
        e.status = RunStatus::Completed;
        e.sp = base;
    }
};
// A generated function keeps its values in C++ variables. Strings and array handles that are alive while something may collect garbage, and
// arrays too big for the C++ stack, have a home on the script stack as well: such a function reserves `regs` slots there (the garbage
// collectors scan that stack). The home of register n is e.S[base + n], for coroutines the same place the interpreter and snapshots use.
RS_AOT_INLINE bool EnterFrame(Env& e, uint32_t base, uint32_t regs) {
    const size_t need = static_cast<size_t>(base) + regs;
    if (need > e.stackSlots && !GrowStack(e, need)) return false;
    e.sp = static_cast<uint32_t>(need);
    return true;
}
RS_AOT_COLD RunStatus LeaveFault(Env& e);   // after kLeft: completes the fault's call stack with the frames below
RS_AOT_INLINE RunStatus Done(Env& e, int64_t fuel, Slot ret) {
    e.ctx.fuel = fuel;
    e.ctx.frames.pop_back();
    if (e.ctx.frames.empty()) e.ctx.ret = ret;
    return RunStatus::Completed;
}

// ---- typed values <-> 64-bit slots -------------------------------------------------------------------------------------------------------------
template <class T> RS_AOT_INLINE uint64_t Bits(T v) {
    if constexpr (std::is_same_v<T, bool>) return v ? 1u : 0u;
    else if constexpr (std::is_same_v<T, float>) return std::bit_cast<uint32_t>(v);
    else if constexpr (std::is_same_v<T, double>) return std::bit_cast<uint64_t>(v);
    else if constexpr (std::is_signed_v<T>) return static_cast<uint64_t>(static_cast<int64_t>(v));
    else return static_cast<uint64_t>(v);
}
template <class T> RS_AOT_INLINE T From(uint64_t b) {
    if constexpr (std::is_same_v<T, bool>) return b != 0;
    else if constexpr (std::is_same_v<T, float>) return std::bit_cast<float>(static_cast<uint32_t>(b));
    else if constexpr (std::is_same_v<T, double>) return std::bit_cast<double>(b);
    else return static_cast<T>(b);
}
template <class T> RS_AOT_INLINE Slot ToS(T v) { return Slot::FromU(Bits(v)); }
// Typed read / write of a slot in memory. Little-endian machines touch only the bytes of the value where that is equivalent.
template <class T> RS_AOT_INLINE T Ld(const Slot& s) {
    if constexpr (std::endian::native == std::endian::little && !std::is_same_v<T, bool>) { T v; std::memcpy(&v, static_cast<const void*>(&s), sizeof v); return v; }
    else return From<T>(s.bits);
}
template <class T> RS_AOT_INLINE void St(Slot& s, T v) { s.bits = Bits(v); }
// The same for a slot that always holds values of type T (array elements, globals): the upper half of a float slot is zero already.
template <class T> RS_AOT_INLINE void StSame(Slot& s, T v) {
    if constexpr (std::endian::native == std::endian::little && std::is_same_v<T, float>) std::memcpy(static_cast<void*>(&s), &v, sizeof v);
    else s.bits = Bits(v);
}

// ---- checked arithmetic: true = the operation faults ---------------------------------------------------------------------------------------------
// RSCRIPT_AOT_PORTABLE: use the code for compilers without overflow builtins everywhere (to test it).
#if (defined(__GNUC__) || defined(__clang__)) && !defined(RSCRIPT_AOT_PORTABLE)
template <class T> RS_AOT_INLINE bool AddOv(T a, T b, T& r) { return __builtin_add_overflow(a, b, &r); }
template <class T> RS_AOT_INLINE bool SubOv(T a, T b, T& r) { return __builtin_sub_overflow(a, b, &r); }
template <class T> RS_AOT_INLINE bool MulOv(T a, T b, T& r) { return __builtin_mul_overflow(a, b, &r); }
template <class T> RS_AOT_INLINE bool AddKOv(T a, int32_t k, T& r) { return __builtin_add_overflow(a, k, &r); }
#else
template <class T> RS_AOT_INLINE bool AddOv(T a, T b, T& r) { return IntOps<T>::Add(a, b, r); }
template <class T> RS_AOT_INLINE bool SubOv(T a, T b, T& r) { return IntOps<T>::Sub(a, b, r); }
template <class T> RS_AOT_INLINE bool MulOv(T a, T b, T& r) { return IntOps<T>::Mul(a, b, r); }
template <class T> RS_AOT_INLINE bool AddKOv(T a, int32_t k, T& r) { return IntOps<T>::AddK(a, k, r); }
#endif
template <class T> RS_AOT_INLINE bool DivOv(T a, T b, T& r) { return IntOps<T>::Div(a, b, r); }
template <class T> RS_AOT_INLINE bool NegOv(T a, T& r) { return IntOps<T>::Neg(a, r); }
// Checked conversion, the typed form of detail::Convert: true = the value is not representable.
template <class S, class D> RS_AOT_INLINE bool CvtBad(S v, D& r) {
    if constexpr (std::is_floating_point_v<S>) {
        if constexpr (std::is_same_v<S, double> && std::is_same_v<D, float>) {
            r = static_cast<float>(v);
            return std::isfinite(v) && !std::isfinite(r);
        } else if constexpr (std::is_floating_point_v<D>) {
            r = static_cast<D>(v);
            return false;
        } else {
            // in range after truncation: lo - 1 < v < hi (both exact in double; for 64-bit targets v has no fraction near the lower limit)
            const double x = static_cast<double>(v);
            constexpr double hi = static_cast<double>(std::numeric_limits<D>::max() / 2 + 1) * 2.0;
            bool ok;
            if constexpr (!std::is_signed_v<D>) ok = x > -1.0 && x < hi;
            else if constexpr (sizeof(D) == 8) ok = x >= -hi && x < hi;
            else ok = x > -hi - 1.0 && x < hi;
            if (!ok) return true;
            r = static_cast<D>(x);
            return false;
        }
    } else if constexpr (std::is_floating_point_v<D>) {
        r = static_cast<D>(v);
        return false;
    } else {
        r = static_cast<D>(v);
        return !std::in_range<D>(v);
    }
}

// ---- dynamic arrays --------------------------------------------------------------------------------------------------------------------------------
// A decoded array handle: where the elements are and how many. Generated code keeps it in two locals, and loads it again after anything that
// may have changed the array. The empty array and an invalid handle decode to length 0, so a failed bounds check finds out which one it was.
// W is the width of a slot in the buffer (detail::ArrayLayout), known from the element type when the code is generated.
struct View { unsigned char* p = nullptr; uint64_t n = 0; };
RS_AOT_COLD void PackArray(Env& e, uint64_t handle, TypeId elem);   // an array built by host code: plain slots so far
template <uint32_t W> RS_AOT_INLINE void LoadView(Env& e, uint64_t handle, uint32_t stride, TypeId elem, View& v) {
    ::rscript::detail::ArrayBuf* b = e.im.ArrGet(Slot::FromU(handle));
    if (!b || b->stride != stride) { v.p = nullptr; v.n = 0; return; }
    if constexpr (W < 8) if (b->width != W) PackArray(e, handle, elem);
    v.p = b->Bytes();
    v.n = b->length;
}
template <uint32_t W> RS_AOT_INLINE void LoadRawView(Env& e, uint64_t handle, TypeId elem, View& v) {   // counts slots instead of elements
    ::rscript::detail::ArrayBuf* b = e.im.ArrGet(Slot::FromU(handle));
    if (!b) { v.p = nullptr; v.n = 0; return; }
    if constexpr (W < 8) if (b->width != W) PackArray(e, handle, elem);
    v.p = b->Bytes();
    v.n = b->Slots();
}
// The slot `pos` of the buffer as a T, the type of that field.
template <uint32_t W, class T> RS_AOT_INLINE T Elem(const View& v, uint64_t pos) {
    const unsigned char* const p = v.p + pos * W;
    if constexpr (W == 8) return Ld<T>(*reinterpret_cast<const Slot*>(p));
    else if constexpr (std::is_same_v<T, bool>) return *p != 0;
    else if constexpr (W == 1 || sizeof(T) == 4) { T x; std::memcpy(&x, p, sizeof x); return x; }
    else { std::conditional_t<std::is_signed_v<T>, int32_t, uint32_t> x; std::memcpy(&x, p, 4); return static_cast<T>(x); }
}
template <uint32_t W, class T> RS_AOT_INLINE void PutElem(unsigned char* p, T x) {
    if constexpr (W == 8) StSame(*reinterpret_cast<Slot*>(p), x);
    else if constexpr (W == 1) *p = static_cast<unsigned char>(x);
    else if constexpr (sizeof(T) == 4) std::memcpy(p, &x, 4);
    else { const uint32_t y = static_cast<uint32_t>(Bits(x)); std::memcpy(p, &y, 4); }
}
template <uint32_t W, class T> RS_AOT_INLINE void SetElem(const View& v, uint64_t pos, T x) { PutElem<W>(v.p + pos * W, x); }
// `a.Add(x)` when the buffer has room; false = use ArrayAdd.
template <uint32_t W, class... V> RS_AOT_INLINE bool ArrayPush(Env& e, uint64_t handle, V... v) {
    ::rscript::detail::ArrayBuf* b = e.im.ArrGet(Slot::FromU(handle));
    constexpr size_t n = sizeof...(V);
    if (!b || b->stride != n || b->width != W || b->length >= b->capacity || e.im.arraySlotsLive + n > e.im.limits.maxArraySlots) return false;
    e.im.arraySlotsLive += n;
    unsigned char* p = b->Bytes() + b->length * (n * W);
    ((PutElem<W>(p, v), p += W), ...);
    ++b->length;
    return true;
}
// An element access whose element type the generator does not know. false = FaultArray says why.
bool ElemGet(Env& e, uint64_t handle, uint64_t index, uint32_t stride, uint32_t field, uint64_t& out);
bool ElemSet(Env& e, uint64_t handle, uint64_t index, uint32_t stride, uint32_t field, uint64_t value);

// ---- strings -----------------------------------------------------------------------------------------------------------------------------------------
// One text has one handle (Instance::Impl::Intern), so comparing strings is comparing handles.
RS_AOT_INLINE bool StringEqual(const Env& e, uint64_t a, uint64_t b) { return a == b || (!e.im.uniqueStrings && StringEqualSlow(e, a, b)); }

// ---- native functions ----------------------------------------------------------------------------------------------------------------------------------
// A host function as one generated function sees it. `Sig` is its signature over the canonical C++ types (see NativeDecl::Direct): bound once
// per activation, then called like a C++ function pointer when the host registered exactly that signature, through its typed adapter when
// it converts arguments or takes the NativeCall, and through the slot thunk otherwise.
template <class Sig> struct Native;
template <class R, class... A> struct Native<R(A...)> {
    using Direct = R (*)(void (*)(), NativeCall&, A...);
    R (*exact)(A...);
    Direct direct;
    void (*fn)();
    const NativeFunction* f;
    RS_AOT_INLINE explicit Native(const NativeFunction* n)
        : exact(n->exact ? reinterpret_cast<R (*)(A...)>(n->fn) : nullptr), direct(reinterpret_cast<Direct>(n->direct)), fn(n->fn), f(n) {}
};
template <class R, class... A> RS_AOT_NOINLINE bool CallThunk(Env& e, const NativeFunction* f, R* out, A... a) {
    Slot s[sizeof...(A) + 1] = {ToS(a)...};
    const bool ok = f->thunk(f->fn, e.call, s, s);
    if constexpr (!std::is_void_v<R>) *out = From<R>(s[0].bits);
    return ok;
}
// false: the native failed (FaultNative says how)
template <class R, class... A> RS_AOT_INLINE bool Invoke(Env& e, const Native<R(A...)>& n, R& out, A... a) {
    if (n.exact) { out = n.exact(a...); return true; }
    if (n.direct) { out = n.direct(n.fn, e.call, a...); return !e.call.failed; }
    return CallThunk<R, A...>(e, n.f, &out, a...);
}
template <class... A> RS_AOT_INLINE bool InvokeVoid(Env& e, const Native<void(A...)>& n, A... a) {
    if (n.exact) { n.exact(a...); return true; }
    if (n.direct) { n.direct(n.fn, e.call, a...); return !e.call.failed; }
    return CallThunk<void, A...>(e, n.f, nullptr, a...);
}
// A result of several slots (a struct, an Option ...): `s` has room for the result and for the arguments.
template <class... A> RS_AOT_INLINE bool InvokeMulti(Env& e, const NativeFunction* f, Slot* s, A... a) {
    if (f->direct) { reinterpret_cast<void (*)(void (*)(), NativeCall&, Slot*, A...)>(f->direct)(f->fn, e.call, s, a...); return !e.call.failed; }
    size_t i = 0;
    ((s[i++] = ToS(a)), ...);
    return f->thunk(f->fn, e.call, s, s);
}
// After a native that may have created strings; its result is in the frame already.
RS_AOT_INLINE void NativeSafePoint(Env& e) { if (!e.worker && e.im.strGcWanted) e.im.CollectStrings(); }

// ---- the engine's own math natives: the same functions, without the call --------------------------------------------------------------------------------
// rscript_runtime.cpp registers these very functions, so a script computes the same values however it runs.
namespace lib {
#define RS_AOT_MATH1(NAME, FN)                                                   \
    RS_AOT_INLINE float NAME(float x) { return FN(x); }                          \
    RS_AOT_INLINE double NAME(double x) { return FN(x); }
RS_AOT_MATH1(Sqrt, std::sqrt) RS_AOT_MATH1(Sin, std::sin) RS_AOT_MATH1(Cos, std::cos) RS_AOT_MATH1(Tan, std::tan) RS_AOT_MATH1(Asin, std::asin)
RS_AOT_MATH1(Acos, std::acos) RS_AOT_MATH1(Atan, std::atan) RS_AOT_MATH1(Exp, std::exp) RS_AOT_MATH1(Log, std::log) RS_AOT_MATH1(Floor, std::floor)
RS_AOT_MATH1(Ceil, std::ceil) RS_AOT_MATH1(Round, std::round) RS_AOT_MATH1(Trunc, std::trunc)
#undef RS_AOT_MATH1
RS_AOT_INLINE float Atan2(float y, float x) { return std::atan2(y, x); }
RS_AOT_INLINE double Atan2(double y, double x) { return std::atan2(y, x); }
RS_AOT_INLINE float Pow(float a, float b) { return std::pow(a, b); }
RS_AOT_INLINE double Pow(double a, double b) { return std::pow(a, b); }
RS_AOT_INLINE float Fmod(float a, float b) { return std::fmod(a, b); }
RS_AOT_INLINE double Fmod(double a, double b) { return std::fmod(a, b); }
RS_AOT_INLINE bool IsNaN(float x) { return std::isnan(x); }
RS_AOT_INLINE bool IsNaN(double x) { return std::isnan(x); }
RS_AOT_INLINE bool IsFinite(float x) { return std::isfinite(x); }
RS_AOT_INLINE bool IsFinite(double x) { return std::isfinite(x); }
RS_AOT_INLINE uint64_t Rand64Advance(uint64_t state) { return state + 0x9E3779B97F4A7C15ull; }
RS_AOT_INLINE uint64_t Rand64Mix(uint64_t z) {
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
}  // namespace lib

}  // namespace rscript::aot
