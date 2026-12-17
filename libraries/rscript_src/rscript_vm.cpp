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
#include "../rscript_aot_rt.h"

#include <algorithm>
#include <cmath>
#ifdef RSCRIPT_TRACE
#include <cstdio>
#endif

namespace rscript {
namespace detail {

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

namespace {
// The free contexts of a thread. The array needs no destructor, so it can still be used while the program shuts down: a script host with static
// lifetime runs OnStop after the thread's other objects are gone (`closed`), and then contexts are simply created and deleted.
struct ContextPool {
    static constexpr uint32_t kKept = 8;
    ExecContext* free[kKept];
    uint32_t count;
    bool closed;
};
thread_local ContextPool t_contexts{};
struct ContextPoolCloser {
    ~ContextPoolCloser() {
        t_contexts.closed = true;
        while (t_contexts.count > 0) delete t_contexts.free[--t_contexts.count];
    }
    void Arm() const {}   // using the object makes sure that its destructor runs when the thread ends
};
thread_local ContextPoolCloser t_contextsCloser;
}  // namespace

ContextLease::ContextLease() {
    ContextPool& pool = t_contexts;
    if (pool.count > 0) {
        c_ = pool.free[--pool.count];
        c_->taskId = 0;
        return;
    }
    c_ = new ExecContext();
    if (!pool.closed) t_contextsCloser.Arm();
}
ContextLease::~ContextLease() {
    if (c_->stack.capacity() > (1u << 14)) std::vector<Slot>().swap(c_->stack);
    ContextPool& pool = t_contexts;
    if (!pool.closed && pool.count < ContextPool::kKept) pool.free[pool.count++] = c_;
    else delete c_;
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
    ctx.nativeDepth = 0;
    ctx.depthBias = 0;
    ctx.secondary.clear();
    if (ctx.fault.kind != FaultKind::None || !ctx.fault.message.empty()) ctx.fault = Fault();   // pooled contexts: skip the reset when clean
    return true;
}

void UnwindDefers(Instance& inst, ExecContext& ctx, std::vector<Fault>* secondary) {
    const Module& m = *inst.GetImpl()->module;
    Fault primary = ctx.fault;
    if (secondary) secondary->insert(secondary->end(), ctx.secondary.begin(), ctx.secondary.end());
    ctx.secondary.clear();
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

#define DO_INCJLT(T) { T r_; if (IntOps<T>::AddK(IntOps<T>::Load(R[in.a]), 1, r_)) FAULT(FaultKind::IntegerOverflow, "integer overflow in loop counter"); R[in.a] = IntOps<T>::Store(r_); if (r_ < IntOps<T>::Load(R[in.b])) TAKE_JUMP(); }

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

// Sorts an array of single-slot elements, ascending and stable.
template <class T, class Less> void SortAs(ArrayBuf& b, Less less) {
    T* const p = reinterpret_cast<T*>(b.mem.get());
    std::stable_sort(p, p + b.length, less);
}
void SortElems(Instance::Impl& im, ArrayBuf& b, uint32_t kind) {
    if (b.width == 8) { SortAs<Slot>(b, [&](Slot x, Slot y) { return ElemLess(im, kind, x, y); }); return; }
    std::vector<Slot> v(b.length);   // packed: decoded, sorted, written back
    for (size_t i = 0; i < v.size(); ++i) v[i] = b.Get(i, 0);
    auto sort = [&](auto less) { std::stable_sort(v.begin(), v.end(), less); };
    if (kind == kKindSigned) sort([](Slot x, Slot y) { return x.I() < y.I(); });
    else if (kind == kKindF32) sort([](Slot x, Slot y) { const float p = x.F32(), q = y.F32(); return (!std::isnan(p) && std::isnan(q)) || p < q; });
    else sort([](Slot x, Slot y) { return x.U() < y.U(); });
    for (size_t i = 0; i < v.size(); ++i) b.Set(i, 0, v[i]);
}

}  // namespace

bool ArrAlgoExec(Instance::Impl& im, Slot* R, const Instr& in, FaultKind& fkind, std::string& fmsg) {
    const uint32_t stride = static_cast<uint32_t>(in.imm & kArrStrideMask);
    const bool noStr = (in.imm & kArrNoStrings) != 0;
    const uint32_t sub = in.c & 0xFFu, kind = in.c >> 8;
    std::string err;
    detail::ArrayBuf* ab = im.ArrGet(R[in.a]);
    if (!ab && R[in.a].bits != 0) { fkind = FaultKind::InvalidState; fmsg = "invalid dynamic array handle"; return false; }
    if (ab && ab->stride != stride) { fkind = FaultKind::InvalidState; fmsg = "array element size mismatch"; return false; }
    const uint64_t len = ab ? ab->length : 0;
    auto elem = [&](uint64_t i) { return ab->Get(static_cast<size_t>(i), 0); };                          // single-slot elements, or the key of a map entry
    auto erase = [&](uint64_t first, uint64_t count) { ab->Erase(static_cast<size_t>(first), static_cast<size_t>(count)); im.arraySlotsLive -= static_cast<size_t>(count) * stride; };
    auto swapElems = [&](uint64_t i, uint64_t j) { std::swap_ranges(ab->Elem(static_cast<size_t>(i)), ab->Elem(static_cast<size_t>(i)) + ab->ElemBytes(), ab->Elem(static_cast<size_t>(j))); };
    auto create = [&]() {   // an empty array has no buffer yet
        Slot out;
        if (!im.ArrAlloc(stride, 0, out, err, noStr, ArrLayoutOf(*im.module, ArrElemType(in.imm)))) { fkind = FaultKind::OutOfMemory; fmsg = err; return false; }
        R[in.a] = out;
        ab = im.ArrGet(out);
        return true;
    };
    auto insert = [&](uint64_t i, const Slot* values) {
        if (!ab && !create()) return false;
        if (!im.ArrGrow(*ab, ab->length + 1, err)) { fkind = FaultKind::OutOfMemory; fmsg = err; return false; }
        ab = im.ArrGet(R[in.a]);                      // the heap may have moved
        const size_t p = static_cast<size_t>(i);
        std::memmove(ab->Elem(p) + ab->ElemBytes(), ab->Elem(p), (ab->length - 1 - p) * ab->ElemBytes());
        for (uint32_t f = 0; f < stride; ++f) ab->Set(p, f, values[f]);
        return true;
    };

    if (sub >= kAlgoMapGet && sub <= kAlgoMapTryGet) {
        // Map<K, V>: entries are sorted by key (single-slot keys at slot 0 of each entry); binary search for the first key >= k.
        const Slot key = R[in.b];
        uint64_t lo = 0, hi = len;
        while (lo < hi) {
            const uint64_t mid = lo + (hi - lo) / 2;
            if (ElemLess(im, kind, elem(mid), key)) lo = mid + 1; else hi = mid;
        }
        const bool found = lo < len && ElemEqual(im, kind, elem(lo), key);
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
                for (uint32_t i = stride - 1; i >= 1; --i) R[in.b + i] = ab->Get(static_cast<size_t>(lo), i);   // the key slot is overwritten last
            } else {
                for (uint32_t i = 1; i < stride; ++i) R[in.b + i] = Slot::FromI(0);
            }
            R[in.b] = Slot::FromB(found);
            return true;
        }
        if (sub == kAlgoMapRemove) {
            if (found) erase(lo, 1);
            R[in.b] = Slot::FromB(found);
            return true;
        }
        // kAlgoMapSet
        if (found) {
            for (uint32_t i = 1; i < stride; ++i) ab->Set(static_cast<size_t>(lo), i, R[in.b + i]);
            return true;
        }
        return insert(lo, &R[in.b]);
    }
    if (sub == kAlgoInsert) {
        const uint64_t ix = R[in.b].U();
        if (ix > len) return IndexFault(ix, len, fkind, fmsg);
        return insert(ix, &R[in.b + 1]);
    }
    if (sub == kAlgoSwapRemove) {
        const uint64_t ix = R[in.b].U();
        if (ix >= len) return IndexFault(ix, len, fkind, fmsg);
        if (ix + 1 != len) std::memcpy(ab->Elem(static_cast<size_t>(ix)), ab->Elem(static_cast<size_t>(len - 1)), ab->ElemBytes());
        erase(len - 1, 1);
        return true;
    }
    if (sub == kAlgoReverse) {
        for (uint64_t i = 0, j = len; i + 1 < j; ++i, --j) swapElems(i, j - 1);
        return true;
    }
    if (sub == kAlgoSwap) {
        const uint64_t i = R[in.b].U(), j = R[in.b + 1].U();
        if (i >= len) return IndexFault(i, len, fkind, fmsg);
        if (j >= len) return IndexFault(j, len, fkind, fmsg);
        if (i != j) swapElems(i, j);
        return true;
    }
    if (sub == kAlgoIndexOf || sub == kAlgoContains) {
        const Slot v = R[in.b];
        int64_t found = -1;
        for (uint64_t i = 0; i < len; ++i) {
            if (ElemEqual(im, kind, elem(i), v)) { found = static_cast<int64_t>(i); break; }
        }
        R[in.b] = sub == kAlgoIndexOf ? Slot::FromI(found) : Slot::FromB(found >= 0);
        return true;
    }
    if (sub == kAlgoSum || sub == kAlgoMin || sub == kAlgoMax) {
        const bool fl = kind == kKindF32 || kind == kKindF64;
        if (sub == kAlgoSum) {
            if (kind == kKindF32) { float s = 0; for (uint64_t i = 0; i < len; ++i) s += elem(i).F32(); R[in.b] = Slot::FromF32(s); }
            else if (kind == kKindF64) { double s = 0; for (uint64_t i = 0; i < len; ++i) s += elem(i).F64(); R[in.b] = Slot::FromF64(s); }
            else if (kind == kKindSigned) {
                int64_t s = 0;
                for (uint64_t i = 0; i < len; ++i) {   // portable overflow check (no __builtin_add_overflow on MSVC)
                    const int64_t v = elem(i).I();
                    if (v > 0 ? s > std::numeric_limits<int64_t>::max() - v : s < std::numeric_limits<int64_t>::min() - v) { fkind = FaultKind::IntegerOverflow; fmsg = "integer overflow in Sum"; return false; }
                    s += v;
                }
                R[in.b] = Slot::FromI(s);
            } else {
                uint64_t s = 0;
                for (uint64_t i = 0; i < len; ++i) {
                    const uint64_t v = elem(i).U();
                    if (s > std::numeric_limits<uint64_t>::max() - v) { fkind = FaultKind::IntegerOverflow; fmsg = "integer overflow in Sum"; return false; }
                    s += v;
                }
                R[in.b] = Slot::FromU(s);
            }
            return true;
        }
        if (len == 0) { fkind = FaultKind::IndexOutOfRange; fmsg = std::string(sub == kAlgoMin ? "Min" : "Max") + " of an empty array"; return false; }
        Slot best = elem(0);
        for (uint64_t i = 0; i < len; ++i) {
            const Slot v = elem(i);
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
        if (len > 1) SortElems(im, *ab, kind);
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
        if (count > 0) erase(start, count);
        return true;
    }
    if (sub == kAlgoRemove) {
        const Slot v = R[in.b];
        int64_t found = -1;
        for (uint64_t i = 0; i < len; ++i) {
            if (ElemEqual(im, kind, elem(i), v)) { found = static_cast<int64_t>(i); break; }
        }
        if (found >= 0) erase(static_cast<uint64_t>(found), 1);
        R[in.b] = Slot::FromB(found >= 0);
        return true;
    }
    if (sub == kAlgoAddRange) {
        const uint64_t sfirst = R[in.b + 1].U(), slen = R[in.b + 2].U();
        if (slen == 0) return true;
        detail::ArrayBuf* sb = im.ArrGet(R[in.b]);
        if (!sb || sb->stride != stride || sfirst + slen > sb->length) {
            fkind = FaultKind::IndexOutOfRange;
            fmsg = "AddRange: the source span is outside its array (the array was freed or shrunk)";
            return false;
        }
        if (!ab && !create()) return false;           // an empty destination (the source cannot be the destination here)
        const size_t old = ab->length;
        if (!im.ArrGrow(*ab, old + static_cast<size_t>(slen), err)) { fkind = FaultKind::OutOfMemory; fmsg = err; return false; }
        ab = im.ArrGet(R[in.a]);                      // the heap may have moved: fetch both buffers again
        sb = im.ArrGet(R[in.b]);
        CopyElems(*ab, old, *sb, static_cast<size_t>(sfirst), static_cast<size_t>(slen));   // a.AddRange(a): the source stays where it was in the buffer
        return true;
    }
    fkind = FaultKind::InvalidState;
    fmsg = "unknown array operation";
    return false;
}

RunStatus StepInstruction(aot::Env& env, uint32_t stepPc);

#ifdef RSCRIPT_AOT_STATS
std::atomic<uint64_t> g_aotNativeEntries{0}, g_aotSteppedOps{0};
#endif

namespace {
// A native body can start only where a thread of script can start or continue: at the function's first instruction or at a resume point.
bool NativeEntryValid(const FunctionInfo& fi, uint32_t pc) {
    if (pc == fi.codeStart) return true;
    for (const ResumePoint& r : fi.resumes) if (r.pc == pc) return true;
    return false;
}
bool MayEnterNative(const FunctionInfo& fi, const ExecContext& ctx, bool worker) {
    return fi.nativeBody && ctx.nativeDepth < kMaxNativeDepth && (!worker || fi.nativeOnWorkers);
}
RunStatus EnterNative(aot::Env& env, const FunctionInfo& fi) {
#ifdef RSCRIPT_AOT_STATS
    g_aotNativeEntries.fetch_add(1, std::memory_order_relaxed);
#endif
    ++env.ctx.nativeDepth;
    const RunStatus st = reinterpret_cast<aot::NativeBodyFn>(fi.nativeBody)(env);
    --env.ctx.nativeDepth;
    return st;
}
struct ActiveScope {   // GC roots for the dynamic-array heap (owner thread only)
    Instance::Impl& im_; bool on_;
    ActiveScope(Instance::Impl& i, ExecContext* c, bool on) : im_(i), on_(on) { if (on_) im_.activeCtx.push_back(c); }
    ~ActiveScope() { if (on_) im_.activeCtx.pop_back(); }
};

// The scratch state a native function needs around it. Building it costs about as much as a short script function, so the owner thread
// keeps one per instance for calls that are not nested.
RunStatus RunNative(Instance& inst, ExecContext& ctx, bool worker, NativeScratch& s) {
    Instance::Impl& im = *inst.GetImpl();
    const FunctionInfo& fi = im.module->functions[ctx.frames.back().func];
    ActiveScope scope(im, &ctx, !worker);
    s.call.instance = &inst;
    s.call.owner = im.owner;
    s.call.worker = worker;
    aot::Env env{inst, im, *im.module, ctx, im.globals.data(), worker, s.call, s.fkind, s.fmsg, s.err, s.joined, im.natives.data()};
    return EnterNative(env, fi);
}

RunStatus Interpret(Instance& inst, ExecContext& ctx, bool worker, uint32_t stopDepth);
}  // namespace

// Runs the top frame. Native AOT: a function with a native body runs as C++ when it is entered at its start or at a resume point of a
// coroutine; when it returns into an interpreted caller, the interpreter carries on there.
RunStatus RunContext(Instance& inst, ExecContext& ctx, bool worker, uint32_t stopDepth) {
    Instance::Impl& im = *inst.GetImpl();
    const Frame& top = ctx.frames.back();
    const FunctionInfo& fi = im.module->functions[top.func];
    if (MayEnterNative(fi, ctx, worker) && NativeEntryValid(fi, top.pc)) {
        RunStatus st;
        if (!worker && !im.nativeScratchBusy) {
            im.nativeScratchBusy = true;
            st = RunNative(inst, ctx, worker, im.nativeScratch);
            im.nativeScratchBusy = false;
        } else {
            NativeScratch own;
            st = RunNative(inst, ctx, worker, own);
        }
        if (st != RunStatus::Completed || ctx.frames.size() <= stopDepth) return st;
    }
    return Interpret(inst, ctx, worker, stopDepth);
}

namespace {
#define RS_VM_STEP 0
#include "rscript_vm_dispatch.inc"
#include "rscript_vm_loop.inc"
#undef RS_VM_STEP
}  // namespace
#define RS_VM_STEP 1
#include "rscript_vm_dispatch.inc"
#include "rscript_vm_loop.inc"
#undef RS_VM_STEP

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
