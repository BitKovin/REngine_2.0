// rscript_runtime.cpp - Engine (registration, compile pipeline, instance creation) and Instance
// (calls, globals, deterministic coroutine scheduler, tasks).
#ifndef RSCRIPT_INTERNAL
#define RSCRIPT_INTERNAL
#endif
#include "../rscript.h"
#include "../rscript_aot.h"
#include "../rscript_aot_rt.h"

#include <charconv>
#include <cmath>
#include <cstdio>

namespace rscript {

using detail::ExecContext;
using detail::InstanceAccess;
using detail::RunStatus;
using detail::Task;

// ---------------------------------------------------------------------------
// NativeCall
// ---------------------------------------------------------------------------
std::string_view NativeCall::Str(Slot s) const { return instance->GetImpl()->Str(s); }
uint32_t NativeCall::MaxStringBytes() const { return instance->GetImpl()->limits.maxStringBytes; }

Slot NativeCall::MakeArray(const Slot* elems, size_t count, bool hasStrings) {
    if (worker) { Fail("array results are not available to worker-thread natives"); return Slot(); }
    if (count == 0) return Slot();   // the empty array is the zero handle
    Instance::Impl* im = instance->GetImpl();
    Slot out;
    std::string err;
    if (!im->ArrAlloc(1, count, out, err, !hasStrings)) { Fail(err, FaultKind::OutOfMemory); return Slot(); }
    detail::ArrayBuf* b = im->ArrGet(out);
    for (size_t i = 0; i < count; ++i) b->Set(i, 0, elems[i]);
    return out;
}

bool NativeCall::ReadArray(Slot handle, std::vector<Slot>& out) const {
    out.clear();
    if (handle.bits == 0) return true;   // the empty array
    detail::ArrayBuf* b = instance->GetImpl()->ArrGet(handle);
    if (!b || b->stride != 1) return false;
    out.resize(b->length);
    for (size_t i = 0; i < out.size(); ++i) out[i] = b->Get(i, 0);
    return true;
}

Slot NativeCall::MakeStr(std::string_view v) {
    if (worker) { Fail("string results are not available to worker-thread natives"); return Slot(); }
    Slot out;
    if (!instance->GetImpl()->Intern(v, out)) { Fail("dynamic string limit exceeded", FaultKind::OutOfMemory); return Slot(); }
    return out;
}

// ---------------------------------------------------------------------------
// Instance::Impl
// ---------------------------------------------------------------------------
bool Instance::Impl::Intern(std::string_view s, Slot& out) {
    if (s.size() > limits.maxStringBytes) return false;
    const uint32_t hash = detail::StrTable::Hash(s);
    const uint32_t found = dynIndex.Find(s, hash, dynStrings);
    if (found != UINT32_MAX) { out = Slot::FromU(found | kDynStringBit); return true; }
    const uint32_t literal = module->literals_.Find(s, hash, module->strings);
    if (literal != UINT32_MAX) { out = Slot::FromU(literal); return true; }
    if (strLive >= limits.maxDynamicStrings) return false;
    uint32_t idx;
    if (!freeStrings.empty()) { idx = freeStrings.back(); freeStrings.pop_back(); }
    else { idx = static_cast<uint32_t>(dynStrings.size()); dynStrings.emplace_back(); strState.push_back(0); }
    dynStrings[idx].assign(s);
    strState[idx] = 1;
    dynIndex.Insert(idx, hash);
    ++strLive;
    dynBytes += s.size();
    if (strLive >= std::min<size_t>(strGcThreshold, limits.maxDynamicStrings - limits.maxDynamicStrings / 8) || dynBytes >= strBytesThreshold) strGcWanted = true;
    out = Slot::FromU(idx | kDynStringBit);
    return true;
}

// Conservative collection: a slot that merely looks like a live string handle keeps that string alive; nothing else can go
// wrong. Owner thread only, and only at VM safe points (every live string handle is then in a register, global or array).
void Instance::Impl::CollectStrings() {
    if (gcInhibit) return;
    auto mark = [this](const Slot* p, size_t n) {
        for (size_t i = 0; i < n; ++i) {
            uint64_t h = p[i].bits;
            if (!(h & kDynStringBit)) continue;
            uint64_t idx = h & ~kDynStringBit;
            if (idx < strState.size() && strState[static_cast<size_t>(idx)] == 1) strState[static_cast<size_t>(idx)] = 2;
        }
    };
    mark(globals.data(), globals.size());
    for (detail::ExecContext* c : activeCtx) { mark(c->stack.data(), c->stack.size()); mark(&c->ret, 1); }
    for (const auto& up : tasks.Live()) {
        detail::Task& t = *up;
        mark(t.ctx.stack.data(), t.ctx.stack.size());
        mark(&t.ctx.ret, 1);
        mark(&t.pending, 1);
        mark(&t.result, 1);
        mark(t.pendingRest.data(), t.pendingRest.size());
        mark(t.resultRest.data(), t.resultRest.size());
    }
    for (const detail::ArrayBuf& b : arrays) if (b.live && !b.noStrings && b.width == 8) mark(reinterpret_cast<const Slot*>(b.mem.get()), b.Slots());
    for (size_t i = 0; i < strState.size(); ++i) {
        if (strState[i] == 2) { strState[i] = 1; continue; }
        if (strState[i] != 1) continue;
        dynBytes -= dynStrings[i].size();
        if (dynStrings[i].capacity() > 256) std::string().swap(dynStrings[i]); else dynStrings[i].clear();
        strState[i] = 0;
        freeStrings.push_back(static_cast<uint32_t>(i));
        --strLive;
    }
    dynIndex.Retain([this](uint32_t i) { return strState[i] == 1; });
    strGcWanted = false;
    strGcThreshold = std::max<size_t>(1024, strLive * 2);
    strBytesThreshold = std::max<size_t>(1u << 20, dynBytes * 2);
}

// ---- dynamic-array heap ------------------------------------------------------------------------------------------
// Handles are tagged slots (detail::kArrayTag | gen << 32 | index + 1); 0 is the empty array. Buffers are reclaimed by a
// conservative mark-and-sweep over the globals and every register file (a slot that merely looks like a live handle keeps
// that buffer alive, nothing else can go wrong). It only runs on the owner thread, from an allocation.
size_t Instance::Impl::ArrIndex(Slot h) const {
    uint64_t v = h.bits;
    if ((v >> 62) != 1) return SIZE_MAX;
    uint64_t idx = (v & 0xFFFFFFFFull);
    if (idx == 0 || idx > arrays.size()) return SIZE_MAX;
    const detail::ArrayBuf& b = arrays[static_cast<size_t>(idx - 1)];
    if (!b.live || b.gen != static_cast<uint32_t>((v >> 32) & 0x3FFFFFFFull)) return SIZE_MAX;
    return static_cast<size_t>(idx - 1);
}

void Instance::Impl::ReleaseArray(size_t i) {
    detail::ArrayBuf& b = arrays[i];
    if (!b.live) return;
    arraySlotsLive -= b.Slots();
    // Keep the capacity of small buffers so the next array reusing this entry needs no allocation (a steady-state
    // loop that creates and drops arrays never touches the system allocator); big buffers are returned.
    if (b.words > 4096) b.Free(); else b.length = 0;
    b.live = false;
    b.mark = false;
    b.gen = (b.gen + 1) & 0x3FFFFFFFu;
    if (b.gen == 0) b.gen = 1;
    freeArrays.push_back(static_cast<uint32_t>(i));
}

void Instance::Impl::CollectArrays() {
    auto markSlots = [this](const Slot* p, size_t n) {
        for (size_t i = 0; i < n; ++i) {
            size_t idx = ArrIndex(p[i]);
            if (idx != SIZE_MAX) arrays[idx].mark = true;
        }
    };
    markSlots(globals.data(), globals.size());
    for (detail::ExecContext* c : activeCtx) { markSlots(c->stack.data(), c->stack.size()); markSlots(&c->ret, 1); }
    for (const auto& up : tasks.Live()) {
        detail::Task& t = *up;
        markSlots(t.ctx.stack.data(), t.ctx.stack.size());
        markSlots(&t.ctx.ret, 1);
        markSlots(&t.pending, 1);
        markSlots(&t.result, 1);
        markSlots(t.pendingRest.data(), t.pendingRest.size());
        markSlots(t.resultRest.data(), t.resultRest.size());
    }
    for (size_t i = 0; i < arrays.size(); ++i) {
        detail::ArrayBuf& b = arrays[i];
        if (!b.live) continue;
        if (b.mark) { b.mark = false; continue; }
        ReleaseArray(i);
    }
    arrayAllocsSinceGc = 0;
    arrayGcThreshold = std::max<size_t>(4096, arraySlotsLive * 2);
}

bool Instance::Impl::ArrAlloc(uint32_t stride, size_t length, Slot& out, std::string& err, bool noStrings, const detail::ArrayLayout* layout) {
    const size_t slots = length * stride;
    bool collected = false;
    if (!gcInhibit && (arrayAllocsSinceGc >= 4096 || arraySlotsLive + slots > arrayGcThreshold)) { CollectArrays(); collected = true; }
    if (arraySlotsLive + slots > limits.maxArraySlots) {
        // Uncollected garbage counts as live until the next collection, whose threshold can sit above the limit:
        // reclaim it before declaring the script out of memory (as ArrGrow does).
        if (!gcInhibit && !collected) CollectArrays();
        if (arraySlotsLive + slots > limits.maxArraySlots) { err = "dynamic array memory limit exceeded"; return false; }
    }
    uint32_t idx;
    if (!freeArrays.empty()) { idx = freeArrays.back(); freeArrays.pop_back(); }
    else {
        if (arrays.size() >= 0xFFFFFFF0u) { err = "too many dynamic arrays"; return false; }
        idx = static_cast<uint32_t>(arrays.size());
        arrays.emplace_back();
    }
    detail::ArrayBuf& b = arrays[idx];
    b.live = true;
    b.mark = false;
    b.noStrings = noStrings;
    b.Shape(stride, layout);
    b.Resize(length);
    arraySlotsLive += slots;
    ++arrayAllocsSinceGc;
    out = Slot::FromU(detail::kArrayTag | (static_cast<uint64_t>(b.gen) << 32) | (static_cast<uint64_t>(idx) + 1));
    return true;
}

bool Instance::Impl::ArrGrow(detail::ArrayBuf& b, size_t newLength, std::string& err) {
    if (newLength > b.length) {
        if (newLength > limits.maxArraySlots) { err = "dynamic array memory limit exceeded"; return false; }
        const size_t more = (newLength - b.length) * b.stride;
        if (arraySlotsLive + more > limits.maxArraySlots) {
            // try to reclaim garbage once before giving up (b itself stays reachable through its holder's register)
            if (!gcInhibit) CollectArrays();
            if (arraySlotsLive + more > limits.maxArraySlots) { err = "dynamic array memory limit exceeded"; return false; }
        }
        arraySlotsLive += more;
    } else arraySlotsLive -= (b.length - newLength) * b.stride;
    b.Resize(newLength);
    return true;
}

Task* Instance::Impl::FindTask(TaskId id) { return tasks.Find(id); }

// Drops finished `await F()` children (their result was delivered to the awaiting parent when they finished).
void Instance::Impl::ReleaseFinished() {
    for (TaskId id : releaseQueue) {
        Task* t = tasks.Find(id);
        if (!t || !(t->state == TaskState::Completed || t->state == TaskState::Faulted || t->state == TaskState::Cancelled)) continue;
        if (t->parent != 0) {
            if (Task* p = tasks.Find(t->parent)) {
                auto& kids = p->children;
                for (size_t i = kids.size(); i-- > 0;) if (kids[i] == id) { kids.erase(kids.begin() + static_cast<std::ptrdiff_t>(i)); break; }   // keep creation order
            }
        }
        tasks.Erase(id);
    }
    releaseQueue.clear();
}

bool Instance::Impl::CreateTask(uint32_t func, const Slot* args, TaskId parent, TaskId& out, std::string& err, bool autoRel) {
    if (func >= module->functions.size()) { err = "invalid function index"; return false; }
    if (activeTasks >= limits.maxTasks) { err = "task limit exceeded (" + std::to_string(limits.maxTasks) + ")"; return false; }
    const FunctionInfo& fi = module->functions[func];
    const TaskId id = nextTaskId++;
    Task* t = tasks.Create(id);
    t->func = func;
    t->ctx.taskId = id;
    t->isSafe = (fi.flags & kFnSafe) != 0;
    t->autoRelease = autoRel;
    if (!detail::PrepareCall(*self, t->ctx, func, args, fi.params.size())) { tasks.Erase(id); err = "could not prepare task"; return false; }
    t->state = TaskState::Queued;
    t->parent = 0;
    if (parent != 0) {
        Task* p = FindTask(parent);
        if (p) { t->parent = parent; p->children.push_back(id); }
    }
    out = id;
    ++activeTasks;
    ready.push_back(id);
    return true;
}

// ---------------------------------------------------------------------------
// Value conversion (host <-> slots)
// ---------------------------------------------------------------------------
namespace detail {
namespace {

bool IntToSlot(const TypeDesc& d, const ScriptValue& v, Slot& out) {
    const bool sgn = d.kind == TypeKind::Int;
    const int bits = d.bits;
    if (v.kind == ScriptValue::Kind::Int) {
        int64_t x = v.i;
        if (sgn) {
            if (bits < 64) { int64_t lim = static_cast<int64_t>(1) << (bits - 1); if (x < -lim || x >= lim) return false; }
            out = Slot::FromI(x);
            return true;
        }
        if (x < 0) return false;
        if (bits < 64 && static_cast<uint64_t>(x) > ((static_cast<uint64_t>(1) << bits) - 1)) return false;
        out = Slot::FromU(static_cast<uint64_t>(x));
        return true;
    }
    if (v.kind == ScriptValue::Kind::UInt) {
        uint64_t x = v.u;
        if (sgn) {
            uint64_t mx = (static_cast<uint64_t>(1) << (bits - 1)) - 1;
            if (x > mx) return false;
            out = Slot::FromI(static_cast<int64_t>(x));
            return true;
        }
        if (bits < 64 && x > ((static_cast<uint64_t>(1) << bits) - 1)) return false;
        out = Slot::FromU(x);
        return true;
    }
    return false;
}

}  // namespace

bool ValueToSlot(Instance::Impl& im, TypeId t, const ScriptValue& v, Slot& out, std::string& err, bool intern) {
    const TypeDesc& d = im.module->types.Get(t);
    auto mismatch = [&]() { err = "value does not match type '" + d.name + "'"; return false; };
    switch (d.kind) {
        case TypeKind::Bool:
            if (v.kind != ScriptValue::Kind::Bool) return mismatch();
            out = Slot::FromB(v.u != 0);
            return true;
        case TypeKind::Int: case TypeKind::UInt:
            if (!IntToSlot(d, v, out)) { err = "value does not fit in '" + d.name + "' or has the wrong kind"; return false; }
            return true;
        case TypeKind::Float:
            if (d.bits == 32) {
                if (v.kind != ScriptValue::Kind::Float) return mismatch();
                out = Slot::FromF32(static_cast<float>(v.d));
            } else {
                if (v.kind != ScriptValue::Kind::Float && v.kind != ScriptValue::Kind::Double) return mismatch();
                out = Slot::FromF64(v.d);
            }
            return true;
        case TypeKind::String:
            if (v.kind != ScriptValue::Kind::String) return mismatch();
            if (!intern) return true;
            if (!im.Intern(v.s, out)) { err = "dynamic string limit exceeded"; return false; }
            return true;
        case TypeKind::Enum: {
            const TypeDesc& u = im.module->types.Get(d.underlying);
            if (v.kind == ScriptValue::Kind::String) {
                for (const auto& e : d.enumerators)
                    if (e.name == v.s) { out = (u.kind == TypeKind::Int) ? Slot::FromI(e.value) : Slot::FromU(static_cast<uint64_t>(e.value)); return true; }
                err = "enum '" + d.name + "' has no enumerator '" + v.s + "'";
                return false;
            }
            if (!IntToSlot(u, v, out)) return mismatch();
            return true;
        }
        case TypeKind::Handle:
            if (v.kind != ScriptValue::Kind::Handle) return mismatch();
            out = Slot::FromU(v.u);
            return true;
        case TypeKind::Task:
            if (v.kind != ScriptValue::Kind::UInt) return mismatch();
            out = Slot::FromU(v.u);
            return true;
        default:
            err = "type '" + d.name + "' cannot be passed from the host";
            return false;
    }
}

bool SlotToValue(const Instance::Impl& im, TypeId t, Slot s, ScriptValue& out) {
    const TypeDesc& d = im.module->types.Get(t);
    switch (d.kind) {
        case TypeKind::Void: out = ScriptValue(); return true;
        case TypeKind::Bool: out = ScriptValue::Bool(s.B()); return true;
        case TypeKind::Int: out = ScriptValue::Int(s.I()); return true;
        case TypeKind::UInt: out = ScriptValue::UInt(s.U()); return true;
        case TypeKind::Float: out = d.bits == 32 ? ScriptValue::Float(s.F32()) : ScriptValue::Double(s.F64()); return true;
        case TypeKind::String: out = ScriptValue::String(std::string(im.Str(s))); return true;
        case TypeKind::Enum: {
            const TypeDesc& u = im.module->types.Get(d.underlying);
            out = u.kind == TypeKind::Int ? ScriptValue::Int(s.I()) : ScriptValue::UInt(s.U());
            return true;
        }
        case TypeKind::Handle: out = ScriptValue::Handle(s.U()); return true;
        case TypeKind::Task: out = ScriptValue::UInt(s.U()); return true;
        default: return false;
    }
}

namespace {
// Option / Result values may leave their payload fields out (`None` is just the tag).
bool MayOmitFields(const TypeDesc& d) { return !d.fields.empty() && (d.fields[0].name == "$has" || d.fields[0].name == "$ok"); }
}  // namespace

bool ValueToSlots(Instance::Impl& im, TypeId t, const ScriptValue& v, Slot* out, std::string& err, bool intern) {
    const TypeDesc& d = im.module->types.Get(t);
    if (d.kind != TypeKind::Struct) return ValueToSlot(im, t, v, *out, err, intern);
    if (v.kind != ScriptValue::Kind::Struct) { err = "value does not match type '" + d.name + "' (a struct value is expected)"; return false; }
    if (v.items.size() > d.fields.size() || (v.items.size() < d.fields.size() && !MayOmitFields(d))) {
        err = "type '" + d.name + "' has " + std::to_string(d.fields.size()) + " field(s), the value has " + std::to_string(v.items.size());
        return false;
    }
    for (uint32_t i = 0; i < d.slots; ++i) out[i] = Slot();
    for (size_t k = 0; k < v.items.size(); ++k) {
        const StructField& f = d.fields[k];
        std::string e;
        if (!ValueToSlots(im, f.type, v.items[k], out + f.slot, e, intern)) { err = "field '" + f.name + "' of '" + d.name + "': " + e; return false; }
    }
    return true;
}

bool SlotsToValue(const Instance::Impl& im, TypeId t, const Slot* s, ScriptValue& out) {
    const TypeDesc& d = im.module->types.Get(t);
    if (d.kind != TypeKind::Struct) return SlotToValue(im, t, s[0], out);
    std::vector<ScriptValue> items(d.fields.size());
    for (size_t k = 0; k < d.fields.size(); ++k)
        if (!SlotsToValue(im, d.fields[k].type, s + d.fields[k].slot, items[k])) return false;
    out = ScriptValue::Struct(std::move(items));
    return true;
}

bool CanConvertValue(const Module& m, TypeId t, const ScriptValue& v) {
    const TypeDesc& d = m.types.Get(t);
    Slot dummy;
    switch (d.kind) {
        case TypeKind::Struct:
            if (v.kind != ScriptValue::Kind::Struct || v.items.size() > d.fields.size() || (v.items.size() < d.fields.size() && !MayOmitFields(d))) return false;
            for (size_t k = 0; k < v.items.size(); ++k) if (!CanConvertValue(m, d.fields[k].type, v.items[k])) return false;
            return true;
        case TypeKind::Bool: return v.kind == ScriptValue::Kind::Bool;
        case TypeKind::Int: case TypeKind::UInt: return IntToSlot(d, v, dummy);
        case TypeKind::Float:
            return d.bits == 32 ? v.kind == ScriptValue::Kind::Float
                                : (v.kind == ScriptValue::Kind::Float || v.kind == ScriptValue::Kind::Double);
        case TypeKind::String: return v.kind == ScriptValue::Kind::String;
        case TypeKind::Enum: {
            if (v.kind == ScriptValue::Kind::String) {
                for (const auto& e : d.enumerators) if (e.name == v.s) return true;
                return false;
            }
            return IntToSlot(m.types.Get(d.underlying), v, dummy);
        }
        case TypeKind::Handle: return v.kind == ScriptValue::Kind::Handle;
        case TypeKind::Task: return v.kind == ScriptValue::Kind::UInt;
        default: return false;
    }
}

}  // namespace detail

// ---------------------------------------------------------------------------
// Standard natives and the embedded <math> library
// ---------------------------------------------------------------------------
namespace {

// The scalar math natives are the inline functions Native AOT code uses (aot::lib): one definition, so both give the same values.
#define RS_MATH1(NAME)                                             \
    float F_##NAME(float x) { return aot::lib::NAME(x); }          \
    double D_##NAME(double x) { return aot::lib::NAME(x); }
RS_MATH1(Sqrt) RS_MATH1(Sin) RS_MATH1(Cos) RS_MATH1(Tan) RS_MATH1(Asin) RS_MATH1(Acos) RS_MATH1(Atan) RS_MATH1(Exp) RS_MATH1(Log)
RS_MATH1(Floor) RS_MATH1(Ceil) RS_MATH1(Round) RS_MATH1(Trunc)
#undef RS_MATH1
float F_Atan2(float y, float x) { return aot::lib::Atan2(y, x); }
double D_Atan2(double y, double x) { return aot::lib::Atan2(y, x); }
float F_Pow(float a, float b) { return aot::lib::Pow(a, b); }
double D_Pow(double a, double b) { return aot::lib::Pow(a, b); }
float F_Fmod(float a, float b) { return aot::lib::Fmod(a, b); }
double D_Fmod(double a, double b) { return aot::lib::Fmod(a, b); }
bool F_IsNaN(float x) { return aot::lib::IsNaN(x); }
bool D_IsNaN(double x) { return aot::lib::IsNaN(x); }
bool F_IsFinite(float x) { return aot::lib::IsFinite(x); }
bool D_IsFinite(double x) { return aot::lib::IsFinite(x); }

std::string FmtI(int64_t v) { char buf[detail::kNumberChars]; return std::string(buf, detail::FormatInt(buf, v)); }
std::string FmtU(uint64_t v) { char buf[detail::kNumberChars]; return std::string(buf, detail::FormatUInt(buf, v)); }
std::string FmtF(double v) { char buf[detail::kNumberChars]; return std::string(buf, detail::FormatReal(buf, v)); }
std::string FmtF32(float v) { return FmtF(static_cast<double>(v)); }
std::string FmtB(bool v) { return v ? "true" : "false"; }
std::string ToStr_I8(int8_t v) { return FmtI(v); }
std::string ToStr_I16(int16_t v) { return FmtI(v); }
std::string ToStr_I32(int32_t v) { return FmtI(v); }
std::string ToStr_I64(int64_t v) { return FmtI(v); }
std::string ToStr_U8(uint8_t v) { return FmtU(v); }
std::string ToStr_U16(uint16_t v) { return FmtU(v); }
std::string ToStr_U32(uint32_t v) { return FmtU(v); }
std::string ToStr_U64(uint64_t v) { return FmtU(v); }

}  // namespace

size_t detail::FormatInt(char* buf, int64_t v) {
    if (v >= 0) return FormatUInt(buf, static_cast<uint64_t>(v));
    buf[0] = '-';
    return 1 + FormatUInt(buf + 1, 0 - static_cast<uint64_t>(v));
}
size_t detail::FormatUInt(char* buf, uint64_t v) {
    if (v < 10) { buf[0] = static_cast<char>('0' + v); return 1; }
    if (v < 100) { buf[0] = static_cast<char>('0' + v / 10); buf[1] = static_cast<char>('0' + v % 10); return 2; }
    return static_cast<size_t>(std::to_chars(buf, buf + kNumberChars, v).ptr - buf);
}
size_t detail::FormatReal(char* buf, double v) {
    if (v != v) { std::memcpy(buf, "nan", 3); return 3; }   // the sign of a NaN depends on the processor and on constant folding
    return static_cast<size_t>(std::to_chars(buf, buf + kNumberChars, v, std::chars_format::general, 9).ptr - buf);
}

void Engine::RegisterStandardNatives() {
    const NativeInfo pure = NativeInfo::Pure();
#define RS_REG1(NAME)                                \
    RegisterFunction(#NAME, &F_##NAME, pure);        \
    RegisterFunction(#NAME, &D_##NAME, pure);
    RS_REG1(Sqrt) RS_REG1(Sin) RS_REG1(Cos) RS_REG1(Tan) RS_REG1(Asin) RS_REG1(Acos) RS_REG1(Atan)
    RS_REG1(Exp) RS_REG1(Log) RS_REG1(Floor) RS_REG1(Ceil) RS_REG1(Round) RS_REG1(Trunc)
    RS_REG1(Atan2) RS_REG1(Pow) RS_REG1(Fmod) RS_REG1(IsNaN) RS_REG1(IsFinite)
#undef RS_REG1
    // ToString allocates a script string: deterministic and effect-free, but owner-thread only.
    NativeInfo alloc;
    alloc.domain = ThreadDomain::Owner;
    alloc.effects = kFxAlloc;
    alloc.deterministic = true;
    RegisterFunction("ToString", &ToStr_I8, alloc);
    RegisterFunction("ToString", &ToStr_I16, alloc);
    RegisterFunction("ToString", &ToStr_I32, alloc);
    RegisterFunction("ToString", &ToStr_I64, alloc);
    RegisterFunction("ToString", &ToStr_U8, alloc);
    RegisterFunction("ToString", &ToStr_U16, alloc);
    RegisterFunction("ToString", &ToStr_U32, alloc);
    RegisterFunction("ToString", &ToStr_U64, alloc);
    RegisterFunction("ToString", &FmtF32, alloc);
    RegisterFunction("ToString", &FmtF, alloc);
    RegisterFunction("ToString", &FmtB, alloc);
}

// ---------------------------------------------------------------------------
// Engine
// ---------------------------------------------------------------------------
namespace detail { void AddStandardLibraries(Engine& engine); std::string VectorLibrarySource(); std::string DVectorLibrarySource(); }   // src/rscript_stdlib*.cpp
Engine::Engine() {
    RegisterStandardNatives();
    RegisterStringNatives();
    AddBuiltinLibrary("math/vector", detail::VectorLibrarySource());
    AddBuiltinLibrary("math/dvector", detail::DVectorLibrarySource());
    detail::AddStandardLibraries(*this);   // also installs the default math convention (<math>, <math/quaternion>, ...)
    builtin_.natives = registry_.natives.size();
    builtin_.handles = registry_.handles.size();
    builtin_.externs = registry_.externs.size();
    builtin_.structs = registry_.structs.size();
    builtin_.enums = registry_.enums.size();
}
Engine::~Engine() = default;

void Engine::AddBuiltinLibrary(const std::string& name, const std::string& source) { builtinLibs_[name] = source; ++configGeneration_; }

namespace {
// Appends the canonical letter of every slot of a script type; false when the registry does not know the type.
bool AppendCanon(const NativeRegistry& reg, const std::string& type, std::string& out, int depth = 0) {
    static const struct { const char* name; char code; } kScalars[] = {
        {"bool", 'b'}, {"int8", 'c'}, {"int16", 's'}, {"int32", 'i'}, {"int64", 'l'}, {"uint8", 'C'}, {"uint16", 'S'}, {"uint32", 'I'},
        {"uint64", 'L'}, {"float", 'f'}, {"double", 'd'}, {"string", 'L'}};
    for (const auto& s : kScalars) if (type == s.name) { out += s.code; return true; }
    if (type.size() > 2 && type.compare(type.size() - 2, 2, "[]") == 0) { out += 'L'; return true; }
    if (type.compare(0, 9, "callback<") == 0 || reg.FindHandle(type)) { out += 'L'; return true; }
    if (const EnumTypeInfo* e = reg.FindEnum(type)) return AppendCanon(reg, e->underlying, out, depth);
    if (const StructTypeInfo* s = depth < 16 ? reg.FindStruct(type) : nullptr) {
        for (const auto& f : s->fields) if (!AppendCanon(reg, f.type, out, depth + 1)) return false;
        return !s->fields.empty();
    }
    return false;
}
}  // namespace
std::string detail::CanonCodeOf(const NativeRegistry& reg, const std::vector<std::string>& paramTypes, const std::string& retType) {
    std::string r;
    if (retType == "void") r = "v";
    else if (!AppendCanon(reg, retType, r)) return std::string();
    if (r.size() > 1) r = "*";
    r += ":";
    for (const std::string& p : paramTypes) if (!AppendCanon(reg, p, r)) return std::string();
    return r;
}

void Engine::FinishNative(NativeFunction nf, NativeDecl decl, bool method) {
    const size_t n = nf.paramTypes.size();
    for (size_t i = 0; i < decl.paramTypes.size() && i < n; ++i)
        if (!decl.paramTypes[i].empty()) nf.paramTypes[i] = decl.paramTypes[i];
    if (!decl.retType.empty()) nf.retType = decl.retType;
    for (size_t i = 0; i < decl.callbacks.size() && i < n; ++i) {
        if (decl.callbacks[i].empty()) continue;
        std::string name = "callback<";
        for (size_t k = 0; k < decl.callbacks[i].size(); ++k) { if (k) name += "|"; name += decl.callbacks[i][k].Text(); }
        nf.paramTypes[i] = name + ">";
    }
    nf.paramNames.assign(n, std::string());
    nf.paramDefaults.assign(n, std::string());
    const size_t skip = (method && n > 0 && decl.paramNames.size() + 1 == n) ? 1 : 0;   // the receiver is implicit
    if (skip) nf.paramNames[0] = "self";
    nf.declaredNames = decl.paramNames.size();
    nf.acceptedNames = n - skip;
    for (size_t k = 0; k < decl.paramNames.size() && skip + k < n; ++k) {
        nf.paramNames[skip + k] = decl.paramNames[k];
        if (k < decl.paramDefaults.size()) nf.paramDefaults[skip + k] = decl.paramDefaults[k];
    }
    nf.doc = std::move(decl.doc);
    nf.category = std::move(decl.category);
    if (decl.direct) { nf.direct = decl.direct; nf.directCode = std::move(decl.directCode); nf.exact = false; }
    if (nf.direct && nf.directCode != detail::CanonCodeOf(registry_, nf.paramTypes, nf.retType)) {   // a type override changed what a slot holds
        nf.direct = nullptr;
        nf.exact = false;
    }
    nf.signature = detail::CanonicalSignature(nf.name, nf.paramTypes, nf.retType);
    if (registry_.FindBySignature(nf.signature)) return;   // first registration wins
    registry_.natives.push_back(std::move(nf));
    registry_.byName[registry_.natives.back().name].push_back(static_cast<int>(registry_.natives.size() - 1));
}
void Engine::AddHandle(HandleTypeInfo info) {
    if (registry_.FindHandle(info.name)) return;
    if (info.toStable && info.fromStable) info.persistable = true;
    registry_.handles.push_back(std::move(info));
}
void Engine::AddExtern(ExternGlobalInfo info) {
    if (registry_.FindExtern(info.name)) return;
    registry_.externs.push_back(std::move(info));
}
void Engine::AddStruct(StructTypeInfo info) {
    if (registry_.FindStruct(info.name)) return;
    registry_.structs.push_back(std::move(info));
}
void Engine::AddEnum(EnumTypeInfo info) {
    if (registry_.FindEnum(info.name)) return;
    registry_.enums.push_back(std::move(info));
}

CompileResult Engine::Compile(const SourceFile& root, const CompileOptions& options) {
    CompileResult res;
    if (aot::detail::TryServe(*this, root, options, res)) return res;   // a precompiled Native AOT module (rscript_aot.h)
    detail::DiagSink sink;
    sink.AddFile("<unknown>");   // source id 0 is reserved for location-less diagnostics

    detail::PPConfig cfg;
    cfg.defines = options.defines;
    cfg.defines.emplace_back(options.debug ? "SCRIPT_DEBUG" : "SCRIPT_RELEASE", "1");
    cfg.resolver = options.resolver;
    cfg.builtinLibs = &builtinLibs_;
    cfg.maxIncludeDepth = options.maxIncludeDepth;
    cfg.maxMacroDepth = options.maxMacroDepth;
    cfg.maxTokens = options.maxExpandedTokens;

    detail::PPResult pp;
    bool ok = detail::Preprocess(root, cfg, sink, pp);
    detail::Unit unit;
    if (ok) ok = detail::Parse(pp.tokens, sink, unit);
    detail::SemaOut sema;
    if (ok) ok = detail::Analyze(unit, registry_, sink, sema);
    std::shared_ptr<Module> mod;
    if (ok) {
        mod = std::make_shared<Module>();
        ok = detail::GenerateModule(unit, sema, options, pp, sink, *mod);
        if (ok) {
            detail::OptimizeModule(*mod, options.optLevel);
            mod->registrySignature = registry_.Signature();
            uint64_t h = HashString(root.text);
            for (const auto& d : pp.deps) h = HashBytes(&d.hash, sizeof(d.hash), h);
            mod->sourceHash = h;
            if (!options.debug) { mod->dbgFile.clear(); mod->dbgLine.clear(); mod->dbgCol.clear(); }
            std::vector<Diagnostic> verr;
            if (!VerifyModule(*mod, verr)) {
                for (auto& d : verr) { d.message = "internal compiler error: " + d.message; sink.diags.push_back(std::move(d)); }
                ok = false;
            }
        }
    }
    res.diagnostics = std::move(sink.diags);
    res.dependencies = pp.deps;
    res.includes = pp.includes;
    res.ok = ok && !res.HasErrors();
    if (res.ok) res.module = mod;
#ifdef RSCRIPT_AOT_CORPUS
    aot::detail::CorpusRecord(*this, root, options, res);
#endif
    return res;
}

std::shared_ptr<const Module> Engine::LoadModule(const uint8_t* data, size_t size, std::vector<Diagnostic>& errors) {
    auto mod = std::make_shared<Module>();
    if (!DeserializeModule(data, size, *mod, errors)) return nullptr;
    if (!VerifyModule(*mod, errors)) return nullptr;
    return mod;
}

std::unique_ptr<Instance> Engine::CreateInstance(std::shared_ptr<const Module> module, const InstanceDesc& desc,
                                                 std::vector<std::string>* errors) {
    std::vector<std::string> local;
    std::vector<std::string>& errs = errors ? *errors : local;
    if (!module) { errs.push_back("null module"); return nullptr; }
    std::unique_ptr<Instance> inst(InstanceAccess::Create());
    InstanceAccess::ModuleRef(*inst) = module;
    InstanceAccess::EngineRef(*inst) = this;
    InstanceAccess::Desc(*inst) = desc;
    auto& implRef = InstanceAccess::ImplRef(*inst);
    implRef = std::make_unique<Instance::Impl>();
    Instance::Impl& im = *implRef;
    im.self = inst.get();
    im.module = module.get();
    im.owner = desc.ownerContext;
    im.limits = desc.limits;

    const Module& m = *module;
    im.uniqueStrings = m.literals_.Count() == m.strings.size();
    bool ok = true;
    for (const auto& n : m.natives) {
        const NativeFunction* f = registry_.FindBySignature(n.signature);
        if (!f) { errs.push_back("native function '" + n.signature + "' required by the module is not registered"); ok = false; }
        else if (!f->Implemented()) { errs.push_back("native function '" + n.signature + "' is only declared (imported from a manifest); this engine has no implementation for it"); ok = false; }
        else if (n.async != (f->async != nullptr)) {
            errs.push_back("native function '" + n.signature + "' is " + (f->async ? "asynchronous" : "synchronous") + " in the registry but the module was compiled for an " + (n.async ? "asynchronous" : "synchronous") + " one");
            ok = false;
        }
        im.natives.push_back(f);
        Instance::Impl::AsyncSig as;
        if (f && f->async) {
            for (const auto& pn : f->paramTypes) {
                const TypeId pt = m.types.Find(pn);
                if (pt == tid::Error) { errs.push_back("async native '" + n.signature + "': parameter type '" + pn + "' is not known to the module"); ok = false; }
                as.params.push_back(pt);
            }
            as.ret = f->retType == "void" ? tid::Void : m.types.Find(f->retType);
            if (as.ret == tid::Error) { errs.push_back("async native '" + n.signature + "': result type '" + f->retType + "' is not known to the module"); ok = false; }
            if (!f->async->start) { errs.push_back("async native '" + n.signature + "' has no start function"); ok = false; }
        }
        im.asyncSigs.push_back(std::move(as));
    }
    for (const auto& e : m.externs) {
        const ExternGlobalInfo* x = registry_.FindExtern(e.name);
        if (!x) { errs.push_back("extern global '" + e.name + "' required by the module is not registered"); ok = false; }
        else if (!x->read) { errs.push_back("extern global '" + e.name + "' is only declared (imported from a manifest); this engine has no implementation for it"); ok = false; }
        else if (x->type != m.types.Name(e.type)) { errs.push_back("extern global '" + e.name + "' has type '" + x->type + "' but the module expects '" + m.types.Name(e.type) + "'"); ok = false; }
        im.externs.push_back(x);
    }
    for (const auto& t : m.types.types) {
        if (t.kind == TypeKind::Handle && !registry_.FindHandle(t.name)) {
            errs.push_back("native handle type '" + t.name + "' required by the module is not registered");
            ok = false;
        }
    }
    if (!ok) return nullptr;

    im.globals.assign(m.numGlobalSlots, Slot());
    auto findLifecycle = [&](const char* name, bool allowCoroutine, bool takesDelta) -> int32_t {
        for (int32_t idx : m.FindFunctionsByName(name)) {
            const FunctionInfo& f = m.functions[static_cast<size_t>(idx)];
            if (f.IsCoroutine() && !allowCoroutine) continue;
            if (takesDelta) { if (f.params.size() == 1 && (f.params[0] == tid::F32 || f.params[0] == tid::F64)) return idx; }
            else if (f.params.empty()) return idx;
        }
        return -1;
    };
    im.onStart = findLifecycle("OnStart", true, false);
    im.onUpdate = findLifecycle("OnUpdate", false, true);
    im.onStop = findLifecycle("OnStop", false, false);
    im.onAfterRestore = findLifecycle("OnAfterRestore", false, false);

    if (m.initFunction >= 0) {
        ExecContext ctx;
        if (!detail::PrepareCall(*inst, ctx, static_cast<uint32_t>(m.initFunction), nullptr, 0)) { errs.push_back("cannot start global initialisation"); return nullptr; }
        ctx.fuel = static_cast<int64_t>(im.limits.maxTicksPerCall);
        RunStatus st = detail::RunContext(*inst, ctx, false);
        if (st != RunStatus::Completed) {
            errs.push_back("global initialisation failed: " + FormatFault(ctx.fault));
            return nullptr;
        }
    }
    for (const auto& kv : desc.overrides) {
        int32_t gi = m.FindGlobal(kv.first);
        if (gi < 0) { errs.push_back("override for unknown global '" + kv.first + "'"); ok = false; continue; }
        const GlobalInfo& g = m.globals[static_cast<size_t>(gi)];
        if (!(g.flags & kGlobalExpose)) { errs.push_back("global '" + kv.first + "' is not marked [Expose]"); ok = false; continue; }
        if (g.hasRange && (kv.second.kind == ScriptValue::Kind::Float || kv.second.kind == ScriptValue::Kind::Double ||
                           kv.second.kind == ScriptValue::Kind::Int || kv.second.kind == ScriptValue::Kind::UInt)) {
            double v = kv.second.kind == ScriptValue::Kind::Int ? static_cast<double>(kv.second.i)
                     : kv.second.kind == ScriptValue::Kind::UInt ? static_cast<double>(kv.second.u) : kv.second.d;
            if (v < g.rangeMin || v > g.rangeMax) { errs.push_back("override for '" + kv.first + "' is outside its [Range]"); ok = false; continue; }
        }
        Slot s;
        std::string e;
        if (!detail::ValueToSlot(im, g.type, kv.second, s, e, true)) { errs.push_back("override for '" + kv.first + "': " + e); ok = false; continue; }
        im.globals[g.slot] = s;
    }
    if (!ok) return nullptr;
    return inst;
}

// ---------------------------------------------------------------------------
// Instance
// ---------------------------------------------------------------------------
Instance::Instance() = default;
Instance::~Instance() = default;

namespace {

bool IsTerminal(TaskState s) { return s == TaskState::Completed || s == TaskState::Faulted || s == TaskState::Cancelled; }

void ReportFault(Instance& inst, const Fault& f) {
    auto& list = InstanceAccess::FaultList(inst);
    if (list.size() >= 256) list.erase(list.begin());
    list.push_back(f);
    auto& h = InstanceAccess::Handler(inst);
    if (h) h(f);
}

// Runs a function to completion on a pooled context. No CallResult, no ScriptValue: the typed host API uses this directly.
// On failure the fault is reported to the instance (fault list and handler) and copied to *faultOut when given.
bool RunSyncCore(Instance& inst, uint32_t func, const Slot* args, size_t n, Slot& ret, Fault* faultOut, std::string* err, std::vector<Slot>* retAll = nullptr) {
    Instance::Impl& im = *inst.GetImpl();
    const detail::ContextLease lease;
    ExecContext& ctx = *lease;
    if (!detail::PrepareCall(inst, ctx, func, args, n)) { if (err) *err = "could not prepare the call"; return false; }
    ctx.fuel = static_cast<int64_t>(im.limits.maxTicksPerCall);
    RunStatus st = detail::RunContext(inst, ctx, false);
    int64_t used = static_cast<int64_t>(im.limits.maxTicksPerCall) - ctx.fuel;
    if (used > 0) InstanceAccess::Ticks(inst) += static_cast<uint64_t>(used);
    if (st == RunStatus::Completed) {
        ret = ctx.ret;
        if (retAll) {   // a struct / tuple / Option result: slots 0.. of the root frame
            const uint32_t k = im.module->types.Slots(im.module->functions[func].ret);
            retAll->assign(ctx.stack.begin(), ctx.stack.begin() + static_cast<std::ptrdiff_t>(std::min<size_t>(k, ctx.stack.size())));
            if (!retAll->empty()) (*retAll)[0] = ctx.ret;
        }
        return true;
    }
    Fault f = ctx.fault;
    if (st != RunStatus::Faulted) {
        f = detail::MakeFault(*im.module, ctx, FaultKind::InvalidState, "a synchronous function tried to suspend", ctx.frames.empty() ? 0 : ctx.frames.back().pc);
    }
    std::vector<Fault> secondary;
    ctx.fault = f;
    detail::UnwindDefers(inst, ctx, &secondary);
    ReportFault(inst, f);
    for (const auto& sf : secondary) ReportFault(inst, sf);
    if (faultOut) *faultOut = f;
    return false;
}

CallResult RunSync(Instance& inst, uint32_t func, const Slot* args, size_t n) {
    CallResult r;
    Instance::Impl& im = *inst.GetImpl();
    Slot ret;
    std::vector<Slot> all;
    const TypeId rt = im.module->functions[func].ret;
    const bool multi = im.module->types.Get(rt).kind == TypeKind::Struct;
    if (RunSyncCore(inst, func, args, n, ret, &r.fault, &r.error, multi ? &all : nullptr)) {
        r.status = ExecStatus::Completed;
        if (multi) detail::SlotsToValue(im, rt, all.data(), r.value);
        else detail::SlotToValue(im, rt, ret, r.value);
    } else if (r.error.empty()) {
        r.status = ExecStatus::Faulted;
    }
    return r;
}

// Host arguments are accepted in two forms: one value per declared parameter (a struct parameter is one Kind::Struct value) or
// one value per scalar leaf (FunctionInfo::params; the older form, the same thing when no parameter is a struct).
bool ArgsFit(const Module& m, const FunctionInfo& f, const ScriptValue* args, size_t count) {
    if (count == f.params.size()) {
        for (size_t i = 0; i < count; ++i) if (!detail::CanConvertValue(m, f.params[i], args[i])) return false;
        return true;
    }
    if (count == f.declParams.size()) {
        for (size_t i = 0; i < count; ++i) if (!detail::CanConvertValue(m, f.declParams[i], args[i])) return false;
        return true;
    }
    return false;
}

// Converts host arguments to the flattened register slots of the callee (f.params.size() of them) into `out`.
bool ConvertHostArgs(Instance::Impl& im, const FunctionInfo& f, const ScriptValue* args, size_t count, Slot* out, std::string& err) {
    if (count == f.params.size()) {
        for (size_t i = 0; i < count; ++i) {
            std::string e;
            if (!detail::ValueToSlot(im, f.params[i], args[i], out[i], e, true)) { err = "argument " + std::to_string(i + 1) + ": " + e; return false; }
        }
        return true;
    }
    if (count == f.declParams.size()) {
        size_t pos = 0;
        for (size_t i = 0; i < count; ++i) {
            std::string e;
            if (!detail::ValueToSlots(im, f.declParams[i], args[i], out + pos, e, true)) { err = "argument " + std::to_string(i + 1) + ": " + e; return false; }
            pos += im.module->types.Slots(f.declParams[i]);
        }
        return true;
    }
    err = "'" + f.stableId + "' takes " + std::to_string(f.declParams.size()) + " argument(s), got " + std::to_string(count);
    return false;
}

// Slot storage for one call: inline for the common small case.
struct HostSlots {
    Slot inlineBuf[16];
    std::vector<Slot> heap;
    Slot* data;
    explicit HostSlots(size_t n) { if (n <= 16) data = inlineBuf; else { heap.assign(n, Slot()); data = heap.data(); } }
};

int32_t ResolveFunction(const Module& m, std::string_view name, const std::vector<ScriptValue>& args, bool wantCoroutine,
                        std::string& err) {
    std::vector<int32_t> cands;
    if (name.find('(') != std::string_view::npos) {
        int32_t i = m.FindFunctionById(std::string(name));
        if (i >= 0) cands.push_back(i);
    } else {
        cands = m.FindFunctionsByName(std::string(name));
    }
    if (cands.empty()) { err = "unknown function '" + std::string(name) + "'"; return -1; }
    std::vector<int32_t> fit;
    for (int32_t idx : cands) {
        const FunctionInfo& f = m.functions[static_cast<size_t>(idx)];
        if (ArgsFit(m, f, args.data(), args.size())) fit.push_back(idx);
    }
    if (fit.empty()) {
        err = "no overload of '" + std::string(name) + "' accepts these " + std::to_string(args.size()) + " argument(s); candidates:";
        for (int32_t idx : cands) err += " " + m.functions[static_cast<size_t>(idx)].stableId;
        return -1;
    }
    if (fit.size() > 1) {
        // A candidate whose declared parameter count equals the argument count is the natural match.
        std::vector<int32_t> exact;
        for (int32_t idx : fit) if (m.functions[static_cast<size_t>(idx)].declParams.size() == args.size()) exact.push_back(idx);
        if (exact.size() == 1) fit = exact;
    }
    if (fit.size() > 1) {
        err = "call to '" + std::string(name) + "' is ambiguous; use a full stable id. Candidates:";
        for (int32_t idx : fit) err += " " + m.functions[static_cast<size_t>(idx)].stableId;
        return -1;
    }
    const FunctionInfo& f = m.functions[static_cast<size_t>(fit[0])];
    if (f.IsCoroutine() != wantCoroutine) {
        err = wantCoroutine ? "'" + f.stableId + "' is not a coroutine; use Call" : "'" + f.stableId + "' is a coroutine; use StartCoroutine";
        return -1;
    }
    return fit[0];
}

bool ConvertArgs(Instance::Impl& im, const FunctionInfo& f, const std::vector<ScriptValue>& args, std::vector<Slot>& out, std::string& err) {
    out.assign(f.params.size(), Slot());
    return ConvertHostArgs(im, f, args.data(), args.size(), out.data(), err);
}

}  // namespace

CallResult Instance::CallValues(std::string_view function, const std::vector<ScriptValue>& args) {
    CallResult r;
    if (stopped_) { r.error = "instance is stopped"; return r; }
    // fast path: a unique, non-coroutine function whose arguments all fit (identical outcome to the general path)
    {
        int32_t fi = -1;
        if (function.find('(') != std::string_view::npos) fi = module_->FindFunctionById(function);
        else {
            auto it = module_->functionsByName_.find(function);
            if (it != module_->functionsByName_.end() && it->second.size() == 1) fi = it->second[0];
        }
        if (fi >= 0) {
            const FunctionInfo& f = module_->functions[static_cast<size_t>(fi)];
            if (!f.IsCoroutine() && ArgsFit(*module_, f, args.data(), args.size())) return InvokeValues(FunctionHandle{fi}, args.data(), args.size());
        }
    }
    std::string err;
    int32_t idx = ResolveFunction(*module_, function, args, false, err);
    if (idx < 0) { r.error = err; return r; }
    std::vector<Slot> slots;
    if (!ConvertArgs(*impl_, module_->functions[static_cast<size_t>(idx)], args, slots, err)) { r.error = err; return r; }
    return RunSync(*this, static_cast<uint32_t>(idx), slots.data(), slots.size());
}

FunctionHandle Instance::Find(std::string_view name) const {
    FunctionHandle h;
    int32_t idx = -1;
    if (name.find('(') != std::string_view::npos) idx = module_->FindFunctionById(name);
    else {
        auto it = module_->functionsByName_.find(name);
        if (it != module_->functionsByName_.end() && it->second.size() == 1) idx = it->second[0];
    }
    h.index = idx;
    return h;
}

namespace {
// Shared by InvokeValues / StartCoroutineValues(handle): validates the handle and converts the arguments.
bool PrepareHandleCall(Instance::Impl& im, const Module& m, FunctionHandle fn, const ScriptValue* args, size_t count, bool wantCoroutine,
                       Slot* slots, std::string& err) {
    const FunctionInfo& f = m.functions[static_cast<size_t>(fn.index)];
    if (f.IsCoroutine() != wantCoroutine) {
        err = wantCoroutine ? "'" + f.stableId + "' is not a coroutine; use Call" : "'" + f.stableId + "' is a coroutine; use StartCoroutine";
        return false;
    }
    return ConvertHostArgs(im, f, args, count, slots, err);
}
bool ValidHandle(const Module& m, FunctionHandle fn) { return fn.index >= 0 && static_cast<size_t>(fn.index) < m.functions.size(); }
}  // namespace

const FunctionInfo* Instance::GetFunction(FunctionHandle fn) const {
    return ValidHandle(*module_, fn) ? &module_->functions[static_cast<size_t>(fn.index)] : nullptr;
}
std::string Instance::FunctionId(FunctionHandle fn) const {
    const FunctionInfo* f = GetFunction(fn);
    return f ? f->stableId : std::string();
}

bool Instance::InvokeSlots(FunctionHandle fn, const Slot* args, size_t count, Slot* ret) {
    if (stopped_ || fn.index < 0 || static_cast<size_t>(fn.index) >= module_->functions.size()) return false;
    const FunctionInfo& f = module_->functions[static_cast<size_t>(fn.index)];
    if (f.IsCoroutine() || f.params.size() != count) return false;
    Slot sink;
    return RunSyncCore(*this, static_cast<uint32_t>(fn.index), args, count, ret ? *ret : sink, nullptr, nullptr);
}

bool Instance::InternString(std::string_view text, Slot& out) { return impl_->Intern(text, out); }
std::string Instance::StringValue(Slot s) const { return std::string(impl_->Str(s)); }

CallResult Instance::InvokeValues(FunctionHandle fn, const ScriptValue* args, size_t count) {
    CallResult r;
    if (stopped_) { r.error = "instance is stopped"; return r; }
    if (!ValidHandle(*module_, fn)) { r.error = "invalid function handle"; return r; }
    HostSlots hs(module_->functions[static_cast<size_t>(fn.index)].params.size());
    if (!PrepareHandleCall(*impl_, *module_, fn, args, count, false, hs.data, r.error)) return r;
    return RunSync(*this, static_cast<uint32_t>(fn.index), hs.data, module_->functions[static_cast<size_t>(fn.index)].params.size());
}

CallResult Instance::StartCoroutineValues(FunctionHandle fn, const ScriptValue* args, size_t count, TaskId* outTask) {
    CallResult r;
    if (stopped_) { r.error = "instance is stopped"; return r; }
    if (!ValidHandle(*module_, fn)) { r.error = "invalid function handle"; return r; }
    HostSlots hs(module_->functions[static_cast<size_t>(fn.index)].params.size());
    if (!PrepareHandleCall(*impl_, *module_, fn, args, count, true, hs.data, r.error)) return r;
    TaskId id = 0;
    std::string err;
    if (!impl_->CreateTask(static_cast<uint32_t>(fn.index), hs.data, 0, id, err)) { r.error = err; return r; }
    if (outTask) *outTask = id;
    r.value = ScriptValue::UInt(id);
    return r;
}

CallResult Instance::StartCoroutineValues(std::string_view function, const std::vector<ScriptValue>& args, TaskId* outTask) {
    CallResult r;
    if (stopped_) { r.error = "instance is stopped"; return r; }
    std::string err;
    int32_t idx = ResolveFunction(*module_, function, args, true, err);
    if (idx < 0) { r.error = err; return r; }
    std::vector<Slot> slots;
    if (!ConvertArgs(*impl_, module_->functions[static_cast<size_t>(idx)], args, slots, err)) { r.error = err; return r; }
    TaskId id = 0;
    if (!impl_->CreateTask(static_cast<uint32_t>(idx), slots.data(), 0, id, err)) { r.error = err; return r; }
    if (outTask) *outTask = id;
    r.value = ScriptValue::UInt(id);
    return r;
}

CallResult Instance::Start() {
    CallResult r;
    if (hasStarted_) { r.error = "instance was already started"; return r; }
    hasStarted_ = true;
    if (impl_->onStart < 0) return r;
    const FunctionInfo& f = module_->functions[static_cast<size_t>(impl_->onStart)];
    if (f.IsCoroutine()) {
        TaskId id = 0;
        std::string err;
        if (!impl_->CreateTask(static_cast<uint32_t>(impl_->onStart), nullptr, 0, id, err)) r.error = err;
        return r;
    }
    return RunSync(*this, static_cast<uint32_t>(impl_->onStart), nullptr, 0);
}

void Instance::Update(double deltaTime) {
    if (stopped_) return;
    if (impl_->onUpdate >= 0) {
        const FunctionInfo& f = module_->functions[static_cast<size_t>(impl_->onUpdate)];
        Slot a = f.params[0] == tid::F32 ? Slot::FromF32(static_cast<float>(deltaTime)) : Slot::FromF64(deltaTime);
        Slot sink;
        RunSyncCore(*this, static_cast<uint32_t>(impl_->onUpdate), &a, 1, sink, nullptr, nullptr);
    }
    UpdateCoroutines(deltaTime);
}

void Instance::Stop() {
    if (stopped_) return;
    if (impl_->onStop >= 0) RunSync(*this, static_cast<uint32_t>(impl_->onStop), nullptr, 0);
    CancelAllCoroutines();
    stopped_ = true;
}

// ---- globals --------------------------------------------------------------------------------------
// A struct global is stored as one global per scalar leaf ("pos.x"). The aggregate name ("pos") is reassembled here: the distinct
// path components below the prefix, in declaration order, are the fields; a component that is not itself a global is a nested struct.
static bool AggregateFields(const Module& m, const std::string& prefix, std::vector<std::string>& fields) {
    fields.clear();
    const std::string p = prefix + ".";
    for (const GlobalInfo& g : m.globals) {
        if (g.name.size() <= p.size() || g.name.compare(0, p.size(), p) != 0) continue;
        const size_t dot = g.name.find('.', p.size());
        std::string f = g.name.substr(p.size(), dot == std::string::npos ? std::string::npos : dot - p.size());
        if (std::find(fields.begin(), fields.end(), f) == fields.end()) fields.push_back(std::move(f));
    }
    return !fields.empty();
}

bool Instance::GetGlobalValue(std::string_view name, ScriptValue& out, std::string* error) const {
    int32_t gi = module_->FindGlobal(std::string(name));
    if (gi < 0) {
        std::vector<std::string> fields;
        if (AggregateFields(*module_, std::string(name), fields)) {
            std::vector<ScriptValue> items;
            for (const std::string& f : fields) {
                ScriptValue v;
                if (!GetGlobalValue(std::string(name) + "." + f, v, error)) return false;
                items.push_back(std::move(v));
            }
            out = ScriptValue::Struct(std::move(items));
            return true;
        }
        if (error) *error = "unknown global '" + std::string(name) + "'";
        return false;
    }
    const GlobalInfo& g = module_->globals[static_cast<size_t>(gi)];
    Slot s;
    if (g.flags & kGlobalExtern) {
        const ExternGlobalInfo* x = impl_->externs[g.slot];
        NativeCall nc;
        nc.instance = const_cast<Instance*>(this);
        nc.owner = impl_->owner;
        if (!x || !x->read || !x->read(nc, s)) { if (error) *error = "extern read failed"; return false; }
    } else s = impl_->globals[g.slot];
    return detail::SlotToValue(*impl_, g.type, s, out);
}

bool Instance::SetGlobalValue(std::string_view name, const ScriptValue& value, std::string* error) {
    int32_t gi = module_->FindGlobal(std::string(name));
    if (gi < 0) {
        std::vector<std::string> fields;
        if (AggregateFields(*module_, std::string(name), fields)) {
            if (value.kind != ScriptValue::Kind::Struct || value.items.size() != fields.size()) {
                if (error) *error = "global '" + std::string(name) + "' is a struct with " + std::to_string(fields.size()) + " fields";
                return false;
            }
            ScriptValue before;
            GetGlobalValue(name, before);   // restored if a later field is rejected, so a failed Set changes nothing
            for (size_t i = 0; i < fields.size(); ++i) {
                if (!SetGlobalValue(std::string(name) + "." + fields[i], value.items[i], error)) {
                    for (size_t k = 0; k < i; ++k) SetGlobalValue(std::string(name) + "." + fields[k], before.items[k], nullptr);
                    return false;
                }
            }
            return true;
        }
        if (error) *error = "unknown global '" + std::string(name) + "'";
        return false;
    }
    const GlobalInfo& g = module_->globals[static_cast<size_t>(gi)];
    if (g.flags & kGlobalConst) { if (error) *error = "global '" + std::string(name) + "' is const"; return false; }
    Slot s;
    std::string e;
    if (!detail::ValueToSlot(*impl_, g.type, value, s, e, true)) { if (error) *error = e; return false; }
    if (g.flags & kGlobalExtern) {
        const ExternGlobalInfo* x = impl_->externs[g.slot];
        NativeCall nc;
        nc.instance = this;
        nc.owner = impl_->owner;
        if (!x || !x->write || !x->write(nc, s)) { if (error) *error = "extern global is read-only"; return false; }
        return true;
    }
    impl_->globals[g.slot] = s;
    return true;
}

// ---- tasks ---------------------------------------------------------------------------------------------
// After a snapshot restore: `due` holds the remaining time/frames; restart both clocks at zero and re-register the sleepers.
void Instance::Impl::RebuildTimers() {
    timerClock = 0;
    frameClock = 0;
    timerHeap.clear();
    frameHeap.clear();
    frameNext.clear();
    for (const auto& up : tasks.Live()) {
        const Task& t = *up;
        if (std::isnan(t.due)) continue;
        if (t.state == TaskState::WaitingTimer) timerHeap.push_back({t.due, t.seq, t.id});
        else if (t.state == TaskState::WaitingFrames) (t.due == 1 ? frameNext : frameHeap).push_back({t.due, t.seq, t.id});
    }
    std::sort(frameNext.begin(), frameNext.end(), [](const detail::TimerEntry& a, const detail::TimerEntry& b) { return a.seq < b.seq; });
    std::make_heap(timerHeap.begin(), timerHeap.end(), detail::TimerLater());
    std::make_heap(frameHeap.begin(), frameHeap.end(), detail::TimerLater());
}

namespace {

void FinishTask(Instance& inst, Task& t);
void CancelTask(Instance& inst, Task& t);
void FaultTask(Instance& inst, Task& t, Fault f);

void MakeReady(Instance::Impl& im, Task& t) {
    t.state = TaskState::Ready;
    t.wait = WaitKind::None;
    im.ready.push_back(t.id);
}

// `race` / group waits: the handles sit in the waiter's registers (described by its resume point).
const ResumePoint& AnyPoint(Instance::Impl& im, const Task& w) { return im.module->functions[w.func].resumes[w.resume]; }

void DropAnyWaits(Instance::Impl& im, Task& w, TaskId except) {
    const ResumePoint& rp = AnyPoint(im, w);
    for (uint32_t i = 0; i < rp.anyCount; ++i) {
        TaskId id = w.ctx.stack[static_cast<size_t>(rp.anyBase) + i].U();
        if (id == except) continue;
        if (Task* a = im.FindTask(id)) a->waiters.erase(std::remove(a->waiters.begin(), a->waiters.end(), w.id), a->waiters.end());
    }
}

void DeliverTo(Instance::Impl& im, Task& waiter, const Task& done) {
    waiter.hasPending = true;
    waiter.pendingFault.clear();
    waiter.pendingFaultKind = FaultKind::None;
    if (done.state == TaskState::Completed) {
        waiter.pending = done.hasResult ? done.result : Slot();
        waiter.pendingRest = done.hasResult ? done.resultRest : std::vector<Slot>();
    } else if (done.state == TaskState::Faulted) {
        waiter.pendingFaultKind = FaultKind::AwaitedTaskFaulted;
        waiter.pendingFault = "awaited task " + std::to_string(done.id) + " faulted: " + done.fault.message;
    } else {
        waiter.pendingFaultKind = FaultKind::AwaitedTaskCancelled;
        waiter.pendingFault = "awaited task " + std::to_string(done.id) + " was cancelled";
    }
    MakeReady(im, waiter);
}

void FinishTask(Instance& inst, Task& t) {
    Instance::Impl& im = *inst.GetImpl();
    if (im.activeTasks > 0) --im.activeTasks;
    std::vector<TaskId> kids;
    kids.swap(t.children);
    for (TaskId c : kids) if (Task* ct = im.FindTask(c)) CancelTask(inst, *ct);
    std::vector<TaskId> waiters;
    waiters.swap(t.waiters);
    for (TaskId w : waiters) {
        Task* wt = im.FindTask(w);
        if (!wt || wt->state != TaskState::WaitingTask) continue;
        if (wt->wait == WaitKind::Any) { DropAnyWaits(im, *wt, t.id); MakeReady(im, *wt); }
        else if (wt->awaited == t.id) DeliverTo(im, *wt, t);
    }
    for (TaskId c : kids) {
        Task* ct = im.FindTask(c);
        if (!ct) continue;
        if (IsTerminal(ct->state)) im.tasks.Erase(c);
        else ct->parent = 0;   // still winding down (running segment); becomes a root task
    }
    if (t.parent == 0) im.finishedRoot.push_back(t.id);
    else if (t.autoRelease) im.releaseQueue.push_back(t.id);
}

void EvictFinishedRoot(Instance& inst) {
    Instance::Impl& im = *inst.GetImpl();
    while (im.finishedRoot.size() > im.limits.retainedFinishedRootTasks) {
        TaskId old = im.finishedRoot.front();
        im.finishedRoot.pop_front();
        Task* t = im.FindTask(old);
        if (t && IsTerminal(t->state) && t->parent == 0) im.tasks.Erase(old);
    }
}

void FaultTask(Instance& inst, Task& t, Fault f) {
    f.taskId = t.id;
    t.fault = f;
    t.ctx.fault = f;
    std::vector<Fault> secondary;
    detail::UnwindDefers(inst, t.ctx, &secondary);
    t.state = TaskState::Faulted;
    t.wait = WaitKind::None;
    ReportFault(inst, f);
    for (const auto& s : secondary) ReportFault(inst, s);
    FinishTask(inst, t);
}

void CancelTask(Instance& inst, Task& t) {
    if (IsTerminal(t.state)) return;
    Instance::Impl& im = *inst.GetImpl();
    if (t.nativeIdx >= 0) {   // a native async operation: tell the host to stop; a later completion is ignored
        const NativeFunction* nf = im.natives[static_cast<size_t>(t.nativeIdx)];
        t.state = TaskState::Cancelled;
        t.wait = WaitKind::None;
        if (nf && nf->async && nf->async->cancel) {
            NativeAsyncCall call;
            call.instance = &inst; call.owner = im.owner; call.op = t.id; call.args = t.request;
            nf->async->cancel(call);
        }
        FinishTask(inst, t);
        return;
    }
    if (t.state == TaskState::WaitingTask) {
        if (t.wait == WaitKind::Any) DropAnyWaits(im, t, 0);
        else if (Task* a = im.FindTask(t.awaited)) a->waiters.erase(std::remove(a->waiters.begin(), a->waiters.end(), t.id), a->waiters.end());
    }
    if (t.state == TaskState::Running) { t.cancelRequested = true; return; }
    if (t.state != TaskState::Queued) {
        std::vector<Fault> secondary;
        detail::UnwindDefers(inst, t.ctx, &secondary);
        for (const auto& s : secondary) ReportFault(inst, s);
    }
    t.state = TaskState::Cancelled;
    t.wait = WaitKind::None;
    FinishTask(inst, t);
}

void HandleSuspend(Instance& inst, Task& t) {
    Instance::Impl& im = *inst.GetImpl();
    const detail::SuspendInfo& su = t.ctx.susp;
    t.resume = su.resume;
    t.wait = su.kind;
    t.hasPending = false;
    switch (su.kind) {
        case WaitKind::Timer:
            t.seq = im.nextSeq++; t.state = TaskState::WaitingTimer;
            t.due = im.timerClock + su.amount;
            if (!std::isnan(t.due)) { im.timerHeap.push_back({t.due, t.seq, t.id}); std::push_heap(im.timerHeap.begin(), im.timerHeap.end(), detail::TimerLater()); }
            return;
        case WaitKind::Frames: {
            t.seq = im.nextSeq++; t.state = TaskState::WaitingFrames;
            double k = std::ceil(su.amount);                 // a wait of n frames ends at the n-th next pump, at least the next one
            if (!(k >= 1)) k = std::isnan(su.amount) ? su.amount : 1;
            t.due = im.frameClock + k;
            if (k == 1) im.frameNext.push_back({t.due, t.seq, t.id});
            else if (!std::isnan(t.due)) { im.frameHeap.push_back({t.due, t.seq, t.id}); std::push_heap(im.frameHeap.begin(), im.frameHeap.end(), detail::TimerLater()); }
            return;
        }
        case WaitKind::Task: {
            t.awaited = su.awaited;
            Task* a = im.FindTask(su.awaited);
            const uint32_t pc = t.ctx.frames.empty() ? 0 : t.ctx.frames.back().pc;
            if (!a) {
                FaultTask(inst, t, detail::MakeFault(*im.module, t.ctx, FaultKind::TaskReleased,
                          "awaited task " + std::to_string(su.awaited) + " does not exist or its result was released", pc > 0 ? pc - 1 : 0));
                return;
            }
            if (a == &t) {
                FaultTask(inst, t, detail::MakeFault(*im.module, t.ctx, FaultKind::InvalidArgument, "a task cannot await itself", pc > 0 ? pc - 1 : 0));
                return;
            }
            t.state = TaskState::WaitingTask;
            t.seq = im.nextSeq++;
            if (IsTerminal(a->state)) DeliverTo(im, t, *a);
            else a->waiters.push_back(t.id);
            return;
        }
        case WaitKind::Any: {
            const ResumePoint& rp = AnyPoint(im, t);
            const uint32_t pc = t.ctx.frames.empty() ? 0 : t.ctx.frames.back().pc;
            t.awaited = 0;
            t.state = TaskState::WaitingTask;
            t.seq = im.nextSeq++;
            bool anyDone = false;
            for (uint32_t i = 0; i < rp.anyCount; ++i) {
                TaskId id = t.ctx.stack[static_cast<size_t>(rp.anyBase) + i].U();
                Task* a = im.FindTask(id);
                if (!a || a == &t) {
                    FaultTask(inst, t, detail::MakeFault(*im.module, t.ctx, FaultKind::TaskReleased,
                              "task " + std::to_string(id) + " of a group does not exist or its result was released", pc > 0 ? pc - 1 : 0));
                    return;
                }
                if (IsTerminal(a->state)) anyDone = true;
            }
            if (anyDone) { MakeReady(im, t); return; }
            for (uint32_t i = 0; i < rp.anyCount; ++i) im.FindTask(t.ctx.stack[static_cast<size_t>(rp.anyBase) + i].U())->waiters.push_back(t.id);
            return;
        }
        default:
            FaultTask(inst, t, detail::MakeFault(*im.module, t.ctx, FaultKind::InvalidState, "invalid suspension", 0));
            return;
    }
}

void ApplyOutcome(Instance& inst, Task& t, RunStatus st) {
    Instance::Impl& im = *inst.GetImpl();
    while (st == RunStatus::NeedsOwner) st = detail::RunContext(inst, t.ctx, false);
    int64_t consumed = static_cast<int64_t>(im.limits.maxTicksPerTaskSegment) - t.ctx.fuel;
    im.pumpTicks += consumed > 0 ? static_cast<uint64_t>(consumed) : 1u;
    switch (st) {
        case RunStatus::Completed: {
            t.state = TaskState::Completed;
            t.wait = WaitKind::None;
            if (const TypeId rt = im.module->functions[t.func].ret; rt != tid::Void) {
                t.result = t.ctx.ret;
                t.hasResult = true;
                const uint32_t n = im.module->types.Slots(rt);
                if (n > 1 && t.ctx.stack.size() >= n) t.resultRest.assign(t.ctx.stack.begin() + 1, t.ctx.stack.begin() + n);   // RetN left the value in R[0..n)
            }
            FinishTask(inst, t);
            break;
        }
        case RunStatus::Suspended:
            HandleSuspend(inst, t);
            if (t.cancelRequested && !IsTerminal(t.state)) { t.cancelRequested = false; CancelTask(inst, t); }
            break;
        case RunStatus::Faulted:
            FaultTask(inst, t, t.ctx.fault);
            break;
        default:
            FaultTask(inst, t, detail::MakeFault(*im.module, t.ctx, FaultKind::InvalidState, "unexpected run status", 0));
            break;
    }
}

// Delivers a pending wake-up value (or fault) and marks the task Running. Returns false if the task was
// terminated instead of run.
bool PrepareRun(Instance& inst, Task& t) {
    Instance::Impl& im = *inst.GetImpl();
    if (t.state == TaskState::Ready) {
        const FunctionInfo& fi = im.module->functions[t.func];
        const ResumePoint& rp = fi.resumes[t.resume];
        if (rp.wait == WaitKind::Any) {   // the first finished task in source order wins (deterministic tie-break)
            int64_t winner = -1;
            for (uint32_t i = 0; i < rp.anyCount && winner < 0; ++i) {
                Task* a = im.FindTask(t.ctx.stack[static_cast<size_t>(rp.anyBase) + i].U());
                if (a && IsTerminal(a->state)) winner = i;
            }
            if (winner < 0) {
                FaultTask(inst, t, detail::MakeFault(*im.module, t.ctx, FaultKind::InvalidState, "a task group was woken with no finished task", 0));
                return false;
            }
            t.ctx.stack[rp.dst] = Slot::FromI(winner);
        }
        if (t.hasPending) {
            t.hasPending = false;
            if (t.pendingFaultKind != FaultKind::None) {
                uint32_t pc = t.ctx.frames.empty() ? 0 : t.ctx.frames.back().pc;
                Fault f = detail::MakeFault(*im.module, t.ctx, t.pendingFaultKind, t.pendingFault, pc > 0 ? pc - 1 : 0);
                t.pendingFaultKind = FaultKind::None;
                FaultTask(inst, t, f);
                return false;
            }
            if (rp.hasDst) {
                t.ctx.stack[rp.dst] = t.pending;
                for (size_t i = 0; i < t.pendingRest.size(); ++i) t.ctx.stack[rp.dst + 1 + i] = t.pendingRest[i];
            }
            t.pendingRest.clear();
        }
    }
    t.state = TaskState::Running;
    t.ctx.fuel = static_cast<int64_t>(im.limits.maxTicksPerTaskSegment);
    return true;
}

struct ParallelJob {
    Instance* inst;
    std::vector<Task*>* list;
};
void RunSafeTask(void* user, uint32_t index) {
    ParallelJob* job = static_cast<ParallelJob*>(user);
    Task* t = (*job->list)[index];
    t->outcome = detail::RunContext(*job->inst, t->ctx, true);
}

void RunRound(Instance& inst, const std::vector<TaskId>& ids) {
    Instance::Impl& im = *inst.GetImpl();
    std::vector<Task*>& safeTasks = im.scratchSafe;
    std::vector<Task*>& ownerTasks = im.scratchOwner;
    safeTasks.clear();
    ownerTasks.clear();
    for (TaskId id : ids) {
        Task* t = im.FindTask(id);
        if (!t || (t->state != TaskState::Queued && t->state != TaskState::Ready)) continue;
        if (!PrepareRun(inst, *t)) continue;
        (t->isSafe ? safeTasks : ownerTasks).push_back(t);
    }
    // (1) safe tasks: private contexts only, possibly in parallel; identical results with an inline loop
    if (!safeTasks.empty()) {
        ParallelJob job{&inst, &safeTasks};
        IThreadPool* pool = InstanceAccess::GetEngine(inst).GetThreadPool();
        if (pool && safeTasks.size() > 1) pool->ParallelFor(static_cast<uint32_t>(safeTasks.size()), &RunSafeTask, &job);
        else for (uint32_t i = 0; i < safeTasks.size(); ++i) RunSafeTask(&job, i);
    }
    // (2) owner tasks, sequentially in queue order
    for (Task* t : ownerTasks) {
        if (t->state != TaskState::Running) continue;
        RunStatus st = detail::RunContext(inst, t->ctx, false);
        ApplyOutcome(inst, *t, st);
    }
    // (3) outcomes of safe tasks, in queue order
    for (Task* t : safeTasks) {
        if (t->state != TaskState::Running) continue;
        ApplyOutcome(inst, *t, t->outcome);
    }
}

// The result of a finished task as a host value: slot 0 is `result`, the rest of a struct / tuple / Option is `resultRest`.
void FillResult(const Instance::Impl& im, TypeId type, const Task& t, ScriptValue& out) {
    if (im.module->types.Get(type).kind == TypeKind::Struct) {
        std::vector<Slot> all;
        all.push_back(t.result);
        all.insert(all.end(), t.resultRest.begin(), t.resultRest.end());
        all.resize(std::max<size_t>(all.size(), im.module->types.Slots(type)), Slot());
        detail::SlotsToValue(im, type, all.data(), out);
    } else {
        detail::SlotToValue(im, type, t.result, out);
    }
}

void FillInfo(const Instance::Impl& im, const Task& t, TaskInfo& out) {
    const Module& m = *im.module;
    if (t.nativeIdx >= 0) {   // a native async operation: no script code, no continuation
        out.id = t.id;
        out.parent = t.parent;
        out.function = "native:" + im.natives[static_cast<size_t>(t.nativeIdx)]->signature;
        out.state = t.state;
        out.hasResult = t.hasResult;
        out.fault = t.fault;
        out.waitDescription = t.state == TaskState::WaitingNative ? "native operation" : "";
        out.continuation.clear();
        if (t.hasResult) FillResult(im, im.asyncSigs[static_cast<size_t>(t.nativeIdx)].ret, t, out.result);
        return;
    }
    const FunctionInfo& fi = m.functions[t.func];
    out.id = t.id;
    out.parent = t.parent;
    out.function = fi.stableId;
    out.state = t.state;
    out.hasResult = t.hasResult;
    out.fault = t.fault;
    out.waitDescription.clear();
    out.continuation.clear();
    if (t.state == TaskState::WaitingTimer) out.waitDescription = "timer, " + std::to_string(im.RemainingOf(t)) + "s remaining";
    else if (t.state == TaskState::WaitingFrames) out.waitDescription = "frames, " + std::to_string(static_cast<int64_t>(im.RemainingOf(t))) + " remaining";
    else if (t.state == TaskState::WaitingTask) out.waitDescription = "task " + std::to_string(t.awaited);
    if ((t.state == TaskState::WaitingTimer || t.state == TaskState::WaitingFrames || t.state == TaskState::WaitingTask ||
         t.state == TaskState::Ready) && t.resume < fi.resumes.size())
        out.continuation = fi.resumes[t.resume].id;
    if (t.hasResult) FillResult(im, fi.ret, t, out.result);
}

}  // namespace

void Instance::UpdateCoroutines(double deltaTime) {
    if (stopped_ || impl_->inPump) return;
    Impl& im = *impl_;
    if (!(deltaTime >= 0)) deltaTime = 0;
    simTime_ += deltaTime;
    im.pumpTicks = 0;
    if (im.tasks.Empty() && im.ready.empty() && im.timerHeap.empty() && im.frameHeap.empty() && im.frameNext.empty() && im.releaseQueue.empty() && im.finishedRoot.empty() &&
        tickets_.empty()) {   // a script without coroutines: only the clocks move
        im.timerClock += deltaTime;
        im.frameClock += 1;
        return;
    }
    im.inPump = true;

    // 1. advance the timer and frame clocks exactly once; tasks whose time has come wake in registration order. Sleeping
    //    tasks sit in min-heaps (stale entries of cancelled tasks are dropped when they surface), so idle tasks cost nothing.
    im.timerClock += deltaTime;
    im.frameClock += 1;
    std::vector<Task*>& woken = im.scratchWoken;
    woken.clear();
    auto drain = [&](std::vector<detail::TimerEntry>& heap, double clock, TaskState waiting) {
        while (!heap.empty() && heap.front().due <= clock) {
            const detail::TimerEntry e = heap.front();
            std::pop_heap(heap.begin(), heap.end(), detail::TimerLater());
            heap.pop_back();
            Task* t = im.FindTask(e.id);
            if (t && t->state == waiting && t->seq == e.seq) woken.push_back(t);
        }
        if (heap.size() > 4096 && heap.size() > 4 * static_cast<size_t>(im.activeTasks + 1)) {   // many cancelled sleepers: compact
            size_t w = 0;
            for (const detail::TimerEntry& e : heap) {
                Task* t = im.FindTask(e.id);
                if (t && t->state == waiting && t->seq == e.seq) heap[w++] = e;
            }
            heap.resize(w);
            std::make_heap(heap.begin(), heap.end(), detail::TimerLater());
        }
    };
    drain(im.timerHeap, im.timerClock, TaskState::WaitingTimer);
    drain(im.frameHeap, im.frameClock, TaskState::WaitingFrames);
    // WaitFrames(1) waiters were registered in order, so they need neither a heap nor a sort
    std::vector<detail::TimerEntry>& dueNext = im.scratchFrame;
    dueNext.clear();
    dueNext.swap(im.frameNext);
    if (woken.empty()) {
        for (const detail::TimerEntry& e : dueNext) {
            Task* t = im.FindTask(e.id);
            if (t && t->state == TaskState::WaitingFrames && t->seq == e.seq) MakeReady(im, *t);
        }
    } else {
        for (const detail::TimerEntry& e : dueNext) {
            Task* t = im.FindTask(e.id);
            if (t && t->state == TaskState::WaitingFrames && t->seq == e.seq) woken.push_back(t);
        }
        std::sort(woken.begin(), woken.end(), [](const Task* a, const Task* b) { return a->seq < b->seq; });
        for (Task* t : woken) MakeReady(im, *t);
    }

    // 2. rounds: tasks readied during a round run in the next round of the same pump
    uint32_t rounds = 0;
    while (!im.ready.empty() && im.pumpTicks < im.limits.maxTicksPerUpdate && rounds++ < 4096) {
        im.scratchRound.clear();
        im.scratchRound.swap(im.ready);
        RunRound(*this, im.scratchRound);
    }
    ticks_ += im.pumpTicks;
    im.ReleaseFinished();
    EvictFinishedRoot(*this);
    im.inPump = false;
    EvaluateTickets(deltaTime);
}

void Instance::CancelCoroutine(TaskId id) {
    Task* t = impl_->FindTask(id);
    if (t) CancelTask(*this, *t);
    impl_->ReleaseFinished();
    EvictFinishedRoot(*this);
    EvaluateTickets(0);
}

void Instance::CancelAllCoroutines() {
    std::vector<TaskId> roots, rest;
    for (const Task* t : impl_->tasks.Sorted()) {
        if (IsTerminal(t->state)) continue;
        (t->parent == 0 ? roots : rest).push_back(t->id);
    }
    for (TaskId id : roots) if (Task* t = impl_->FindTask(id)) CancelTask(*this, *t);
    for (TaskId id : rest) if (Task* t = impl_->FindTask(id)) CancelTask(*this, *t);
    impl_->ReleaseFinished();
    EvictFinishedRoot(*this);
    EvaluateTickets(0);
}

bool Instance::GetTask(TaskId id, TaskInfo& out) const {
    const Task* t = impl_->tasks.Find(id);
    if (!t) return false;
    FillInfo(*impl_, *t, out);
    return true;
}

std::vector<TaskInfo> Instance::ListTasks() const {
    std::vector<TaskInfo> v;
    for (const Task* t : impl_->tasks.Sorted()) { TaskInfo ti; FillInfo(*impl_, *t, ti); v.push_back(std::move(ti)); }
    return v;
}

size_t Instance::ActiveTaskCount() const {
    size_t n = 0;
    for (const auto& t : impl_->tasks.Live()) if (!IsTerminal(t->state)) ++n;
    return n;
}

namespace detail {
void CancelTaskById(Instance& inst, TaskId id) {
    if (Task* t = inst.GetImpl()->FindTask(id)) CancelTask(inst, *t);
}
}  // namespace detail

// ---------------------------------------------------------------------------
// Native asynchronous operations (spec 13.4)
// ---------------------------------------------------------------------------
bool NativeAsyncCall::Complete(const ScriptValue& result) { return instance && instance->CompleteNativeOp(op, result); }

bool Instance::Impl::StartNativeOp(int32_t nativeIdx, const Slot* args, TaskId parent, TaskId& out, std::string& err, bool autoRel) {
    if (nativeIdx < 0 || static_cast<size_t>(nativeIdx) >= natives.size() || !natives[static_cast<size_t>(nativeIdx)] || !natives[static_cast<size_t>(nativeIdx)]->async) {
        err = "native operation is not bound";
        return false;
    }
    const NativeFunction* nf = natives[static_cast<size_t>(nativeIdx)];
    if (activeTasks >= limits.maxTasks) { err = "task limit exceeded (" + std::to_string(limits.maxTasks) + ")"; return false; }
    const AsyncSig& sig = asyncSigs[static_cast<size_t>(nativeIdx)];
    std::vector<ScriptValue> request(sig.params.size());
    {
        size_t pos = 0;
        for (size_t i = 0; i < sig.params.size(); ++i) {
            if (!detail::SlotsToValue(*this, sig.params[i], args + pos, request[i])) {
                err = "argument " + std::to_string(i + 1) + " of '" + nf->name + "' cannot be passed to the host";
                return false;
            }
            pos += module->types.Slots(sig.params[i]);
        }
    }
    const TaskId id = nextTaskId++;
    Task* t = tasks.Create(id);
    t->func = detail::kNativeTaskFunc;
    t->nativeIdx = nativeIdx;
    t->ctx.taskId = id;
    t->autoRelease = autoRel;
    t->state = TaskState::WaitingNative;
    t->wait = WaitKind::None;
    t->request = request;
    if (parent != 0) {
        if (Task* p = FindTask(parent)) { t->parent = parent; p->children.push_back(id); }
    }
    ++activeTasks;
    out = id;
    NativeAsyncCall call;
    call.instance = self; call.owner = owner; call.op = id; call.args = std::move(request);
    nf->async->start(call);
    if (call.failed) {
        Task* again = FindTask(id);
        if (again && !IsTerminal(again->state)) {   // undo: nobody has seen the operation
            if (again->parent != 0) if (Task* p = FindTask(again->parent)) p->children.erase(std::remove(p->children.begin(), p->children.end(), id), p->children.end());
            if (activeTasks > 0) --activeTasks;
            tasks.Erase(id);
        }
        err = call.error.empty() ? "native operation '" + nf->name + "' failed to start" : call.error;
        return false;
    }
    return true;
}

bool Instance::CompleteNativeOp(TaskId op, const ScriptValue& result) {
    Impl& im = *impl_;
    Task* t = im.FindTask(op);
    if (!t || t->nativeIdx < 0 || t->state != TaskState::WaitingNative) return false;
    const Impl::AsyncSig& sig = im.asyncSigs[static_cast<size_t>(t->nativeIdx)];
    if (sig.ret != tid::Void) {
        std::vector<Slot> buf(std::max<size_t>(im.module->types.Slots(sig.ret), 1), Slot());
        std::string e;
        if (!detail::ValueToSlots(im, sig.ret, result, buf.data(), e, true)) {
            return FailNativeOp(op, "native operation '" + im.natives[static_cast<size_t>(t->nativeIdx)]->name + "' completed with an invalid result: " + e) && false;
        }
        t->result = buf[0];
        t->resultRest.assign(buf.begin() + 1, buf.end());
        t->hasResult = true;
    }
    t->state = TaskState::Completed;
    t->wait = WaitKind::None;
    FinishTask(*this, *t);
    return true;
}

bool Instance::FailNativeOp(TaskId op, const std::string& message) {
    Impl& im = *impl_;
    Task* t = im.FindTask(op);
    if (!t || t->nativeIdx < 0 || t->state != TaskState::WaitingNative) return false;
    Fault f;
    f.kind = FaultKind::NativeError;
    f.message = message;
    f.taskId = op;
    t->fault = f;
    t->state = TaskState::Faulted;
    t->wait = WaitKind::None;
    ReportFault(*this, f);
    FinishTask(*this, *t);
    return true;
}

size_t Instance::PendingNativeOpCount() const {
    size_t n = 0;
    for (const Task* t : impl_->tasks.Sorted()) if (t->nativeIdx >= 0 && t->state == TaskState::WaitingNative) ++n;
    return n;
}

void Instance::Impl::CancelNativeOpsForSave(Instance& inst) {
    std::vector<TaskId> ids;
    for (const Task* t : tasks.Sorted())
        if (t->nativeIdx >= 0 && t->state == TaskState::WaitingNative && natives[static_cast<size_t>(t->nativeIdx)]->async->policy == AsyncSavePolicy::CancelOnSave)
            ids.push_back(t->id);
    for (TaskId id : ids)
        if (Task* t = FindTask(id)) CancelTask(inst, *t);
}

}  // namespace rscript
