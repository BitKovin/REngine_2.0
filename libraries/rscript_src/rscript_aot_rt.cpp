// rscript_aot_rt.cpp - Native AOT: the services generated functions call (declared in rscript_aot_rt.h): faults and the script call stack, calls
// into interpreted functions, dynamic arrays, strings, natives without a typed entry. Part of the engine library: every program that
// links generated code needs it. The generator itself lives in aotc/ and is never part of a game.
#ifndef RSCRIPT_INTERNAL
#define RSCRIPT_INTERNAL
#endif
#include "../rscript.h"
#include "../rscript_aot_rt.h"

#include <algorithm>

namespace rscript {
namespace detail {
RunStatus StepInstruction(aot::Env& env, uint32_t stepPc);   // rscript_vm.cpp
#ifdef RSCRIPT_AOT_STATS
extern std::atomic<uint64_t> g_aotNativeEntries, g_aotSteppedOps;
#endif
}
namespace aot {

using ::rscript::detail::ArrayBuf;
using ::rscript::detail::ExecContext;
using ::rscript::detail::Frame;

namespace {

const FunctionInfo* FunctionAt(const Module& m, uint32_t pc) {
    for (const FunctionInfo& f : m.functions) if (pc >= f.codeStart && pc < f.codeEnd) return &f;
    return nullptr;
}
// One line of the script call stack: "Function (file:line)".
std::string CallStackEntry(const Module& m, const std::string& name, uint32_t pc) {
    std::string file;
    uint32_t line, col;
    ::rscript::detail::LocationOf(m, pc, file, line, col);
    return line ? name + " (" + file + ":" + std::to_string(line) + ")" : name;
}
int64_t Leave(Env& e, RunStatus status, int64_t fuel) {
    e.status = status;
    e.outFuel = fuel < 0 ? 0 : fuel;
    return kLeft;
}
bool Pending(Env& e, FaultKind kind, std::string message) {
    e.fkind = kind;
    e.fmsg = std::move(message);
    return false;
}

}  // namespace

int64_t FaultAtS(Env& e, uint32_t pc, int64_t fuel, FaultKind kind, const std::string& message) {
    ::rscript::Fault f;
    f.kind = kind;
    f.message = message;
    f.taskId = e.ctx.taskId;
    const FunctionInfo* fi = FunctionAt(e.M, pc);
    f.function = fi ? fi->name : std::string();
    ::rscript::detail::LocationOf(e.M, pc, f.file, f.line, f.column);
    f.callStack.push_back(CallStackEntry(e.M, f.function, pc));
    e.ctx.fault = std::move(f);
    return Leave(e, RunStatus::Faulted, fuel);
}
int64_t FaultAt(Env& e, uint32_t pc, int64_t fuel, Why why) {
    static const struct { FaultKind kind; const char* message; } kReasons[] = {
        {FaultKind::IntegerOverflow, "integer overflow in addition"}, {FaultKind::IntegerOverflow, "integer overflow in subtraction"},
        {FaultKind::IntegerOverflow, "integer overflow in multiplication"}, {FaultKind::IntegerOverflow, "integer overflow in division"},
        {FaultKind::IntegerOverflow, "integer overflow in negation"}, {FaultKind::IntegerOverflow, "integer overflow"},
        {FaultKind::IntegerOverflow, "integer overflow in loop counter"}, {FaultKind::DivideByZero, "integer division by zero"},
        {FaultKind::DivideByZero, "integer remainder by zero"}, {FaultKind::InvalidShift, "shift count out of range"},
        {FaultKind::StackOverflow, "script stack limit exceeded"}, {FaultKind::InvalidBytecode, "array access outside the stack"},
        {FaultKind::InvalidBytecode, "array access outside the globals"}, {FaultKind::InvalidBytecode, "native body ran past the end of its function"}};
    const auto& r = kReasons[static_cast<size_t>(why)];
    return FaultAtS(e, pc, fuel, r.kind, r.message);
}
int64_t FaultPending(Env& e, uint32_t pc, int64_t fuel) { return FaultAtS(e, pc, fuel, e.fkind, e.fmsg); }
int64_t FaultBudget(Env& e, uint32_t pc, bool call) {
    return FaultAtS(e, pc, 0, FaultKind::BudgetExceeded, call ? "execution budget exceeded (runaway recursion?)" : "execution budget exceeded (possible infinite loop)");
}
int64_t FaultIndex(Env& e, uint32_t pc, int64_t fuel, uint64_t index, uint64_t length, const char* what) {
    return FaultAtS(e, pc, fuel, FaultKind::IndexOutOfRange, std::string(what) + " index " + std::to_string(static_cast<int64_t>(index)) + " is out of range (length " + std::to_string(length) + ")");
}
int64_t FaultArray(Env& e, uint32_t pc, int64_t fuel, uint64_t handle, uint64_t index, uint32_t stride) {
    const ArrayBuf* b = e.im.ArrGet(Slot::FromU(handle));
    if (b && stride != 0 && b->stride != stride) return FaultAtS(e, pc, fuel, FaultKind::InvalidState, "array element size mismatch");
    if (!b && handle != 0) return FaultAtS(e, pc, fuel, FaultKind::InvalidState, "invalid dynamic array handle");
    if (stride == 0) return FaultAtS(e, pc, fuel, FaultKind::InvalidState, "invalid dynamic array access");
    return FaultIndex(e, pc, fuel, index, b ? b->length : 0, "array");
}
int64_t FaultConvert(Env& e, uint32_t pc, int64_t fuel, TypeId to) {
    return FaultAtS(e, pc, fuel, FaultKind::InvalidConversion, "value is not representable as " + e.M.types.Name(to));
}
int64_t FaultNative(Env& e, uint32_t pc, int64_t fuel, uint32_t native) {
    const std::string msg = e.call.error.empty() ? "native '" + e.nat[native]->name + "' failed" : e.call.error;
    const FaultKind kind = e.call.failKind;
    e.call.failed = false;   // generated code relies on it being false before every native call
    e.call.error.clear();
    e.call.failKind = FaultKind::NativeError;
    return FaultAtS(e, pc, fuel, kind, msg);
}
int64_t FaultTrap(Env& e, uint32_t pc, int64_t fuel, uint32_t string) { return FaultAtS(e, pc, fuel, FaultKind::Trap, e.M.strings[string]); }

int64_t Unwind(Env& e, uint32_t callPc) {
    if (e.status == RunStatus::Faulted) {
        const FunctionInfo* fi = FunctionAt(e.M, callPc);
        e.ctx.fault.callStack.push_back(CallStackEntry(e.M, fi ? fi->name : std::string(), callPc));
    }
    return kLeft;
}

RunStatus LeaveFault(Env& e) {
    e.ctx.fuel = e.outFuel;
    if (e.status == RunStatus::Faulted)   // the frames below the one that ran natively (its own entry is there already)
        for (size_t i = e.ctx.frames.size() - 1; i-- > 0;) {
            const Frame& f = e.ctx.frames[i];
            e.ctx.fault.callStack.push_back(CallStackEntry(e.M, e.M.functions[f.func].name, f.pc > 0 ? f.pc - 1 : 0));
        }
    return e.status;
}

int64_t StepAt(Env& e, uint32_t pc, uint32_t base, int64_t fuel, bool frame) {
#ifdef RSCRIPT_AOT_STATS
    ::rscript::detail::g_aotSteppedOps.fetch_add(1, std::memory_order_relaxed);
#endif
    ExecContext& ctx = e.ctx;
    ctx.fuel = fuel;
    if (!frame) {
        Frame f;
        f.func = 0;
        f.pc = pc;
        f.base = base;
        ctx.frames.push_back(f);
    }
    const RunStatus st = ::rscript::detail::StepInstruction(e, pc);
    if (!frame) ctx.frames.pop_back();
    e.S = ctx.stack.data();
    if (st == RunStatus::Completed) return ctx.fuel;
    if (st == RunStatus::Faulted) {   // the handler described the fault with the frames it saw: say it again for the generated function
        const FaultKind kind = ctx.fault.kind;
        const std::string msg = ctx.fault.message;
        return FaultAtS(e, pc, ctx.fuel, kind, msg);
    }
    return Leave(e, st, ctx.fuel);
}

int64_t CallOut(Env& e, uint32_t callee, uint32_t callPc, int64_t fuel, int32_t d, const Slot* args, uint32_t nargs, Slot* rets, uint32_t nrets) {
    ExecContext& ctx = e.ctx;
    if (fuel < 0) {   // the caller adds itself to the call stack (Unwind), as for a fault inside the callee
        FaultBudget(e, callPc, true);
        e.ctx.fault.callStack.clear();
        return kLeft;
    }
    const uint32_t used = e.depthTop - static_cast<uint32_t>(d);
    if (used >= e.im.limits.maxCallDepth) {
        FaultAtS(e, callPc, fuel, FaultKind::CallDepth, "maximum call depth exceeded");
        e.ctx.fault.callStack.clear();
        return kLeft;
    }
    const FunctionInfo& fi = e.M.functions[callee];
    const ::rscript::detail::ContextLease c;   // a context of its own
    c->stack.assign(std::max<size_t>(fi.numRegs, 1), Slot());
    std::copy(args, args + nargs, c->stack.begin());
    c->frames.clear();
    Frame f;
    f.func = callee;
    f.pc = fi.codeStart;
    f.base = 0;
    c->frames.push_back(f);
    c->defers.clear();
    c->cleanupRet.clear();
    c->secondary.clear();
    c->ret = Slot();
    c->susp = ::rscript::detail::SuspendInfo();
    c->fault = ::rscript::Fault();
    c->taskId = ctx.taskId;
    c->fuel = fuel;
    c->depthBias = used;
    c->nativeDepth = e.nativeTop - static_cast<uint32_t>(d);   // at the limit the callee, and everything below it, is interpreted
    const RunStatus st = ::rscript::detail::RunContext(e.inst, *c, e.worker);
    int64_t left = c->fuel;
    if (st == RunStatus::Completed) {
        for (uint32_t i = 0; i < nrets; ++i) rets[i] = c->stack[i];
    } else {
        if (st != RunStatus::Faulted) c->fault = ::rscript::detail::MakeFault(e.M, *c, FaultKind::InvalidState, "a synchronous function tried to suspend", callPc);
        const ::rscript::Fault fault = c->fault;
        ::rscript::detail::UnwindDefers(e.inst, *c, &ctx.secondary);
        ctx.fault = fault;
        left = Leave(e, RunStatus::Faulted, left);
    }
    return left;
}

bool GrowStack(Env& e, size_t need) {
    std::vector<Slot>& st = e.ctx.stack;
    if (need > st.size()) {
        if (need > e.im.limits.maxStackSlots) return false;
        st.resize(std::max(need, std::min<size_t>(st.size() * 2, e.im.limits.maxStackSlots)));
    }
    e.S = st.data();
    e.stackSlots = st.size();
    return true;
}

bool ArrayAlgo(Env& e, uint32_t pc, uint32_t base) { return ::rscript::detail::ArrAlgoExec(e.im, e.S + base, e.M.code[pc], e.fkind, e.fmsg); }

bool ReadExtern(Env& e, uint32_t index, uint64_t& out) {
    const ExternGlobalInfo* ex = e.im.externs[index];
    if (!ex || !ex->read) return Pending(e, FaultKind::MissingNative, "extern global is not bound");
    Slot v;
    if (!ex->read(e.call, v)) {
        std::string msg = e.call.error.empty() ? std::string("extern read failed") : e.call.error;
        e.call.failed = false;
        e.call.error.clear();
        return Pending(e, FaultKind::NativeError, std::move(msg));
    }
    out = v.bits;
    return true;
}
bool WriteExtern(Env& e, uint32_t index, uint64_t value) {
    const ExternGlobalInfo* ex = e.im.externs[index];
    if (!ex || !ex->write) return Pending(e, FaultKind::MissingNative, "extern global is not writable");
    if (!ex->write(e.call, Slot::FromU(value))) {
        std::string msg = e.call.error.empty() ? std::string("extern write failed") : e.call.error;
        e.call.failed = false;
        e.call.error.clear();
        return Pending(e, FaultKind::NativeError, std::move(msg));
    }
    return true;
}

namespace {
// The buffer an in/out handle names; an empty array gets one. `handle` is a slot the garbage collectors see.
ArrayBuf* Writable(Env& e, Slot* handle, int32_t imm) {
    Instance::Impl& im = e.im;
    const uint32_t stride = static_cast<uint32_t>(imm & ::rscript::detail::kArrStrideMask);
    ArrayBuf* b = im.ArrGet(*handle);
    if (!b) {
        if (handle->bits != 0) { Pending(e, FaultKind::InvalidState, "invalid dynamic array handle"); return nullptr; }
        Slot out;
        if (!im.ArrAlloc(stride, 0, out, e.err, (imm & ::rscript::detail::kArrNoStrings) != 0, ::rscript::detail::ArrLayoutOf(e.M, ::rscript::detail::ArrElemType(imm)))) {
            Pending(e, FaultKind::OutOfMemory, e.err);
            return nullptr;
        }
        *handle = out;
        b = im.ArrGet(out);
    }
    if (b->stride != stride) { Pending(e, FaultKind::InvalidState, "array element size mismatch"); return nullptr; }
    return b;
}
// Checks a requested length the way the interpreter does.
bool LengthOk(Env& e, int64_t length, uint32_t stride) {
    if (length < 0) return Pending(e, FaultKind::InvalidArgument, "invalid array length " + std::to_string(length));
    const uint64_t n = static_cast<uint64_t>(length);
    if (n > e.im.limits.maxArraySlots || n * stride > e.im.limits.maxArraySlots) return Pending(e, FaultKind::OutOfMemory, "dynamic array memory limit exceeded");
    return true;
}
}  // namespace

bool ArrayAdd(Env& e, Slot* handle, const Slot* value, int32_t imm) {
    ArrayBuf* b = Writable(e, handle, imm);
    if (!b) return false;
    const size_t at = b->length;
    if (!e.im.ArrGrow(*b, at + 1, e.err)) return Pending(e, FaultKind::OutOfMemory, e.err);
    for (uint32_t f = 0; f < b->stride; ++f) b->Set(at, f, value[f]);
    return true;
}
bool ArrayResize(Env& e, Slot* handle, int64_t length, int32_t imm) {
    if (!LengthOk(e, length, 1)) return false;
    if (length == 0 && handle->bits == 0) return true;
    ArrayBuf* b = Writable(e, handle, imm);
    if (!b || !LengthOk(e, length, b->stride)) return false;
    if (!e.im.ArrGrow(*b, static_cast<size_t>(length), e.err)) return Pending(e, FaultKind::OutOfMemory, e.err);
    return true;
}
bool ArrayReserve(Env& e, uint64_t handle, int64_t capacity, int32_t imm) {
    if (!LengthOk(e, capacity, 1)) return false;
    ArrayBuf* b = e.im.ArrGet(Slot::FromU(handle));
    if (!b) return handle == 0 || Pending(e, FaultKind::InvalidState, "invalid dynamic array handle");
    if (b->stride != static_cast<uint32_t>(imm & ::rscript::detail::kArrStrideMask)) return Pending(e, FaultKind::InvalidState, "array element size mismatch");
    if (!LengthOk(e, capacity, b->stride)) return false;
    b->Reserve(static_cast<size_t>(capacity));
    return true;
}
bool ArrayRemoveAt(Env& e, uint64_t handle, uint64_t index) {
    ArrayBuf* b = e.im.ArrGet(Slot::FromU(handle));
    if (!b && handle != 0) return Pending(e, FaultKind::InvalidState, "invalid dynamic array handle");
    const uint64_t len = b ? b->length : 0;
    if (index >= len) return Pending(e, FaultKind::IndexOutOfRange, "array index " + std::to_string(static_cast<int64_t>(index)) + " is out of range (length " + std::to_string(len) + ")");
    b->Erase(static_cast<size_t>(index), 1);
    e.im.arraySlotsLive -= b->stride;
    return true;
}
bool ArrayClear(Env& e, uint64_t handle) {
    ArrayBuf* b = e.im.ArrGet(Slot::FromU(handle));
    if (!b) return handle == 0 || Pending(e, FaultKind::InvalidState, "invalid dynamic array handle");
    e.im.arraySlotsLive -= b->Slots();
    b->length = 0;
    return true;
}
bool ArrayCopy(Env& e, uint64_t handle, uint64_t& out) {
    Instance::Impl& im = e.im;
    const ArrayBuf* b = im.ArrGet(Slot::FromU(handle));
    if (!b && handle != 0) return Pending(e, FaultKind::InvalidState, "invalid dynamic array handle");
    if (!b || b->length == 0) { out = 0; return true; }
    const size_t n = b->length;
    Slot copy;
    if (!im.ArrAlloc(b->stride, n, copy, e.err, b->noStrings, b->layout)) return Pending(e, FaultKind::OutOfMemory, e.err);
    ::rscript::detail::CopyElems(*im.ArrGet(copy), 0, *im.ArrGet(Slot::FromU(handle)), 0, n);   // the heap may have moved
    out = copy.bits;
    return true;
}
void PackArray(Env& e, uint64_t handle, TypeId elem) {
    ArrayBuf* b = e.im.ArrGet(Slot::FromU(handle));
    const ::rscript::detail::ArrayLayout* l = ::rscript::detail::ArrLayoutOf(e.M, elem);
    if (b && l && b->width == 8 && l->stride == b->stride) b->Pack(*l);
}
bool ElemGet(Env& e, uint64_t handle, uint64_t index, uint32_t stride, uint32_t field, uint64_t& out) {
    const ArrayBuf* b = e.im.ArrGet(Slot::FromU(handle));
    if (stride == 0) {   // `index` + `field` count slots
        const uint64_t pos = index + field;
        if (!b || index > 0xFFFFFFFFull || pos >= b->Slots()) return false;
        out = b->Get(static_cast<size_t>(pos / b->stride), static_cast<uint32_t>(pos % b->stride)).bits;
        return true;
    }
    if (!b || b->stride != stride || index >= b->length) return false;
    out = b->Get(static_cast<size_t>(index), field).bits;
    return true;
}
bool ElemSet(Env& e, uint64_t handle, uint64_t index, uint32_t stride, uint32_t field, uint64_t value) {
    ArrayBuf* b = e.im.ArrGet(Slot::FromU(handle));
    if (stride == 0) {
        const uint64_t pos = index + field;
        if (!b || index > 0xFFFFFFFFull || pos >= b->Slots()) return false;
        b->Set(static_cast<size_t>(pos / b->stride), static_cast<uint32_t>(pos % b->stride), Slot::FromU(value));
        return true;
    }
    if (!b || b->stride != stride || index >= b->length) return false;
    b->Set(static_cast<size_t>(index), field, Slot::FromU(value));
    return true;
}
void ArrayFree(Env& e, uint64_t handle) {
    const size_t i = e.im.ArrIndex(Slot::FromU(handle));
    if (i != SIZE_MAX) e.im.ReleaseArray(i);   // a stale or empty handle is simply ignored
}
bool ArrayLength(Env& e, uint64_t handle, uint64_t& out) {
    const ArrayBuf* b = e.im.ArrGet(Slot::FromU(handle));
    out = b ? b->length : 0;
    if (!b && handle != 0) return Pending(e, FaultKind::InvalidState, "invalid dynamic array handle");
    return true;
}

namespace {
inline void CopyText(char* to, const char* from, size_t n) {   // most texts are short: no library call for them
    if (n >= 8 && n <= 16) { uint64_t a, b; std::memcpy(&a, from, 8); std::memcpy(&b, from + n - 8, 8); std::memcpy(to, &a, 8); std::memcpy(to + n - 8, &b, 8); }
    else if (n >= 4 && n < 8) { uint32_t a, b; std::memcpy(&a, from, 4); std::memcpy(&b, from + n - 4, 4); std::memcpy(to, &a, 4); std::memcpy(to + n - 4, &b, 4); }
    else if (n < 4) { for (size_t i = 0; i < n; ++i) to[i] = from[i]; }
    else std::memcpy(to, from, n);
}
bool NewString(Env& e, uint64_t& out, std::string_view text) {
    Slot s;
    if (!e.im.Intern(text, s)) return Pending(e, FaultKind::OutOfMemory, "dynamic string limit exceeded");
    out = s.bits;
    return true;
}
}  // namespace
bool ToString(Env& e, uint64_t& out, int64_t v) { char b[::rscript::detail::kNumberChars]; return NewString(e, out, {b, ::rscript::detail::FormatInt(b, v)}); }
bool ToString(Env& e, uint64_t& out, uint64_t v) { char b[::rscript::detail::kNumberChars]; return NewString(e, out, {b, ::rscript::detail::FormatUInt(b, v)}); }
bool ToString(Env& e, uint64_t& out, double v) { char b[::rscript::detail::kNumberChars]; return NewString(e, out, {b, ::rscript::detail::FormatReal(b, v)}); }
bool ToString(Env& e, uint64_t& out, bool v) { return NewString(e, out, v ? "true" : "false"); }

namespace {
bool FinishConcat(Env& e, uint64_t& out, std::string_view text) {
    Instance::Impl& im = e.im;
    if (text.size() > im.limits.maxStringBytes) return Pending(e, FaultKind::OutOfMemory, "string exceeds the maximum string size");
    if (im.strGcWanted) im.CollectStrings();   // a safe point: the parts are copied, and every other live string is in the frame
    Slot s;
    if (!im.Intern(text, s)) {
        im.CollectStrings();                   // pool full: reclaim garbage once and retry
        if (!im.Intern(text, s)) return Pending(e, FaultKind::OutOfMemory, "dynamic string limit exceeded");
    }
    out = s.bits;
    return true;
}
}  // namespace

bool Concat(Env& e, uint64_t& out, const Slot* parts, uint32_t count) {
    size_t total = 0;
    for (uint32_t i = 0; i < count; ++i) total += e.im.Str(parts[i]).size();
    if (total > e.im.limits.maxStringBytes) return Pending(e, FaultKind::OutOfMemory, "string exceeds the maximum string size");
    char small[256];
    char* to = small;
    if (total > sizeof small) { e.joined.resize(total); to = e.joined.data(); }
    size_t at = 0;
    for (uint32_t i = 0; i < count; ++i) { const std::string_view p = e.im.Str(parts[i]); CopyText(to + at, p.data(), p.size()); at += p.size(); }
    return FinishConcat(e, out, {to, total});
}
bool Concat(Env& e, uint64_t& out, const Text* parts, uint32_t count) {
    using namespace ::rscript::detail;
    size_t most = 0;
    for (uint32_t i = 0; i < count; ++i) most += parts[i].kind == Text::String ? e.im.Str(Slot::FromU(parts[i].bits)).size() : kNumberChars;
    if (most > e.im.limits.maxStringBytes + static_cast<size_t>(count) * kNumberChars) return Pending(e, FaultKind::OutOfMemory, "string exceeds the maximum string size");
    char small[512];
    char* to = small;
    if (most > sizeof small) { e.joined.resize(most); to = e.joined.data(); }
    size_t at = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint64_t v = parts[i].bits;
        switch (parts[i].kind) {
            case Text::String: { const std::string_view p = e.im.Str(Slot::FromU(v)); CopyText(to + at, p.data(), p.size()); at += p.size(); break; }
            case Text::Int: at += FormatInt(to + at, static_cast<int64_t>(v)); break;
            case Text::UInt: at += FormatUInt(to + at, v); break;
            case Text::Real: at += FormatReal(to + at, std::bit_cast<double>(v)); break;
            case Text::Flag: { const std::string_view p = v ? "true" : "false"; CopyText(to + at, p.data(), p.size()); at += p.size(); break; }
        }
    }
    return FinishConcat(e, out, {to, at});
}
bool StringEqualSlow(const Env& e, uint64_t a, uint64_t b) { return e.im.Str(Slot::FromU(a)) == e.im.Str(Slot::FromU(b)); }

void ReadNativeCounters(uint64_t& entries, uint64_t& steps) {
#ifdef RSCRIPT_AOT_STATS
    entries = ::rscript::detail::g_aotNativeEntries.load();
    steps = ::rscript::detail::g_aotSteppedOps.load();
#else
    entries = steps = 0;
#endif
}

}  // namespace aot
}  // namespace rscript
