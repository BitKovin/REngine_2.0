// rscript_snapshot.cpp - script state capture and restore (spec 10.13-10.16, plan phases 15-17).
//
// A snapshot stores logical state only: globals by stable id, tasks with their continuation id, live frame
// fields by stable field id, wait descriptors, pending cleanup ids. Register numbers and instruction
// indices are never persisted, so recompiled code can restore old state when identities still match.
#ifndef RSCRIPT_INTERNAL
#define RSCRIPT_INTERNAL
#endif
#include "../rscript.h"

#include <algorithm>
#include <cstdio>

namespace rscript {

using detail::ExecContext;
using detail::InstanceAccess;
using detail::Task;

// ---------------------------------------------------------------------------
// SnapshotData helpers (migration building blocks)
// ---------------------------------------------------------------------------
SavedGlobal* SnapshotData::FindGlobal(const std::string& id) {
    for (auto& g : globals) if (g.id == id) return &g;
    return nullptr;
}
bool SnapshotData::RenameGlobal(const std::string& oldId, const std::string& newId) {
    SavedGlobal* g = FindGlobal(oldId);
    if (!g || FindGlobal(newId)) return false;
    g->id = newId;
    return true;
}
bool SnapshotData::RemoveGlobal(const std::string& id) {
    for (size_t i = 0; i < globals.size(); ++i)
        if (globals[i].id == id) { globals.erase(globals.begin() + static_cast<std::ptrdiff_t>(i)); return true; }
    return false;
}
bool SnapshotData::RenameFunction(const std::string& oldId, const std::string& newId) {
    bool any = false;
    for (auto& t : tasks) if (t.function == oldId) { t.function = newId; any = true; }
    return any;
}
bool SnapshotData::RenameContinuation(const std::string& function, const std::string& oldId, const std::string& newId) {
    bool any = false;
    for (auto& t : tasks) if (t.function == function && t.continuation == oldId) { t.continuation = newId; any = true; }
    return any;
}
bool SnapshotData::RenameField(const std::string& function, const std::string& oldId, const std::string& newId) {
    bool any = false;
    for (auto& t : tasks) {
        if (t.function != function) continue;
        for (auto& f : t.fields) if (f.id == oldId) { f.id = newId; any = true; }
    }
    return any;
}
bool SnapshotData::ConvertGlobal(const std::string& id, const std::function<bool(SavedValue&)>& fn) {
    SavedGlobal* g = FindGlobal(id);
    return g && fn(g->value);
}

// ---------------------------------------------------------------------------
// Binary encoding (explicit little-endian)
// ---------------------------------------------------------------------------
namespace {

class Writer {
public:
    std::vector<uint8_t> buf;
    void U8(uint8_t v) { buf.push_back(v); }
    void U32(uint32_t v) { for (int i = 0; i < 4; ++i) U8(static_cast<uint8_t>(v >> (8 * i))); }
    void U64(uint64_t v) { for (int i = 0; i < 8; ++i) U8(static_cast<uint8_t>(v >> (8 * i))); }
    void I64(int64_t v) { U64(static_cast<uint64_t>(v)); }
    void F64(double v) { uint64_t b; std::memcpy(&b, &v, 8); U64(b); }
    void Str(const std::string& s) { U32(static_cast<uint32_t>(s.size())); buf.insert(buf.end(), s.begin(), s.end()); }
};

class Reader {
public:
    Reader(const uint8_t* d, size_t n) : p_(d), n_(n) {}
    bool ok = true;
    size_t Remaining() const { return n_ - pos_; }
    bool Need(size_t k) { if (!ok || n_ - pos_ < k) { ok = false; return false; } return true; }
    uint8_t U8() { if (!Need(1)) return 0; return p_[pos_++]; }
    uint32_t U32() { uint32_t v = 0; for (int i = 0; i < 4; ++i) v |= static_cast<uint32_t>(U8()) << (8 * i); return v; }
    uint64_t U64() { uint64_t v = 0; for (int i = 0; i < 8; ++i) v |= static_cast<uint64_t>(U8()) << (8 * i); return v; }
    int64_t I64() { return static_cast<int64_t>(U64()); }
    double F64() { uint64_t b = U64(); double v; std::memcpy(&v, &b, 8); return v; }
    std::string Str() {
        uint32_t len = U32();
        if (!Need(len)) return std::string();
        std::string s(reinterpret_cast<const char*>(p_ + pos_), len);
        pos_ += len;
        return s;
    }
    bool Count(uint32_t count, size_t minBytes) {
        if (!ok) return false;
        if (static_cast<uint64_t>(count) * minBytes > Remaining()) { ok = false; return false; }
        return true;
    }
private:
    const uint8_t* p_;
    size_t n_;
    size_t pos_ = 0;
};

constexpr char kSnapMagic[4] = {'R', 'S', 'S', 'N'};

void WriteValue(Writer& w, const SavedValue& v) {
    w.U8(static_cast<uint8_t>(v.kind));
    w.Str(v.type);
    w.I64(v.i);
    w.U64(v.u);
    w.F64(v.d);
    w.Str(v.s);
    w.U32(static_cast<uint32_t>(v.items.size()));
    for (const auto& it : v.items) WriteValue(w, it);
}
SavedValue ReadValue(Reader& r, int depth = 0) {
    SavedValue v;
    uint8_t k = r.U8();
    if (k > static_cast<uint8_t>(SavedValue::Kind::Struct) || depth > 3) { r.ok = false; return v; }
    v.kind = static_cast<SavedValue::Kind>(k);
    v.type = r.Str();
    v.i = r.I64();
    v.u = r.U64();
    v.d = r.F64();
    v.s = r.Str();
    uint32_t n = r.U32();
    if (!r.Count(n, 30)) return v;
    for (uint32_t i = 0; i < n && r.ok; ++i) v.items.push_back(ReadValue(r, depth + 1));
    return v;
}

}  // namespace

bool EncodeSnapshot(const SnapshotData& d, Snapshot& out) {
    Writer w;
    for (char c : kSnapMagic) w.U8(static_cast<uint8_t>(c));
    w.U32(d.formatVersion);
    w.Str(d.moduleId);
    w.U32(d.scriptStateVersion);
    w.U64(d.sourceHash);
    w.U64(d.registrySignature);
    w.Str(d.instanceId);
    w.Str(d.ownerPersistentId);
    w.F64(d.simTime);
    w.U64(d.nextTaskId);
    w.U64(d.nextSeq);
    w.U32(static_cast<uint32_t>(d.globals.size()));
    for (const auto& g : d.globals) { w.Str(g.id); WriteValue(w, g.value); }
    w.U32(static_cast<uint32_t>(d.tasks.size()));
    for (const auto& t : d.tasks) {
        w.U64(t.id); w.U64(t.parent); w.Str(t.function);
        w.U8(static_cast<uint8_t>(t.state));
        w.Str(t.continuation);
        w.U32(static_cast<uint32_t>(t.fields.size()));
        for (const auto& f : t.fields) { w.Str(f.id); WriteValue(w, f.value); }
        w.U8(static_cast<uint8_t>(t.wait));
        w.F64(t.remaining);
        w.U64(t.awaited);
        w.U64(t.seq);
        w.U32(static_cast<uint32_t>(t.defers.size()));
        for (const auto& s : t.defers) w.Str(s);
        w.U8(t.hasResult ? 1 : 0);
        WriteValue(w, t.result);
        w.Str(t.faultMessage);
        w.U8(t.hasPending ? 1 : 0);
        WriteValue(w, t.pending);
        w.Str(t.pendingFault);
        w.Str(t.nativeSig);
        if (!t.nativeSig.empty()) {
            w.U32(t.opTypeId); w.U32(t.opSchema); w.U8(t.opPolicy);
            w.U32(static_cast<uint32_t>(t.request.size()));
            for (const auto& v : t.request) WriteValue(w, v);
            w.U8(t.hasBlob ? 1 : 0);
            w.Str(t.blob);
        }
        w.U32(static_cast<uint32_t>(t.resultLeaves.size()));
        for (const auto& v : t.resultLeaves) WriteValue(w, v);
        w.U32(static_cast<uint32_t>(t.pendingLeaves.size()));
        for (const auto& v : t.pendingLeaves) WriteValue(w, v);
    }
    w.U32(static_cast<uint32_t>(d.readyOrder.size()));
    for (TaskId id : d.readyOrder) w.U64(id);
    w.U64(HashBytes(w.buf.data(), w.buf.size()));
    out.bytes = std::move(w.buf);
    return true;
}

bool DecodeSnapshot(const Snapshot& snap, SnapshotData& out, std::string& error) {
    const std::vector<uint8_t>& b = snap.bytes;
    if (b.size() < 4 + 4 + 8) { error = "snapshot is too small"; return false; }
    if (std::memcmp(b.data(), kSnapMagic, 4) != 0) { error = "bad snapshot magic"; return false; }
    {
        Reader tail(b.data() + b.size() - 8, 8);
        if (tail.U64() != HashBytes(b.data(), b.size() - 8)) { error = "snapshot checksum mismatch (corrupt or truncated)"; return false; }
    }
    Reader r(b.data() + 4, b.size() - 4 - 8);
    SnapshotData d;
    d.formatVersion = r.U32();
    if (d.formatVersion != kSnapshotFormatVersion) {
        error = "unsupported snapshot format version " + std::to_string(d.formatVersion);
        return false;
    }
    d.moduleId = r.Str();
    d.scriptStateVersion = r.U32();
    d.sourceHash = r.U64();
    d.registrySignature = r.U64();
    d.instanceId = r.Str();
    d.ownerPersistentId = r.Str();
    d.simTime = r.F64();
    d.nextTaskId = r.U64();
    d.nextSeq = r.U64();
    uint32_t ng = r.U32();
    if (r.Count(ng, 40)) {
        for (uint32_t i = 0; i < ng && r.ok; ++i) { SavedGlobal g; g.id = r.Str(); g.value = ReadValue(r); d.globals.push_back(std::move(g)); }
    }
    uint32_t nt = r.U32();
    if (r.Count(nt, 100)) {
        for (uint32_t i = 0; i < nt && r.ok; ++i) {
            SavedTask t;
            t.id = r.U64(); t.parent = r.U64(); t.function = r.Str();
            uint8_t st = r.U8();
            if (st > static_cast<uint8_t>(TaskState::WaitingNative)) { r.ok = false; break; }
            t.state = static_cast<TaskState>(st);
            t.continuation = r.Str();
            uint32_t nf = r.Count(0, 0) ? r.U32() : 0;
            if (!r.Count(nf, 40)) break;
            for (uint32_t k = 0; k < nf && r.ok; ++k) { SavedField f; f.id = r.Str(); f.value = ReadValue(r); t.fields.push_back(std::move(f)); }
            uint8_t wk = r.U8();
            if (wk > static_cast<uint8_t>(WaitKind::Any)) { r.ok = false; break; }
            t.wait = static_cast<WaitKind>(wk);
            t.remaining = r.F64(); t.awaited = r.U64(); t.seq = r.U64();
            uint32_t nd = r.U32();
            if (!r.Count(nd, 4)) break;
            for (uint32_t k = 0; k < nd && r.ok; ++k) t.defers.push_back(r.Str());
            t.hasResult = r.U8() != 0;
            t.result = ReadValue(r);
            t.faultMessage = r.Str();
            t.hasPending = r.U8() != 0;
            t.pending = ReadValue(r);
            t.pendingFault = r.Str();
            t.nativeSig = r.Str();
            if (!t.nativeSig.empty()) {
                t.opTypeId = r.U32(); t.opSchema = r.U32(); t.opPolicy = r.U8();
                uint32_t nr = r.U32();
                if (!r.Count(nr, 30)) break;
                for (uint32_t k = 0; k < nr && r.ok; ++k) t.request.push_back(ReadValue(r));
                t.hasBlob = r.U8() != 0;
                t.blob = r.Str();
            }
            for (auto* leaves : {&t.resultLeaves, &t.pendingLeaves}) {
                uint32_t nl = r.U32();
                if (!r.Count(nl, 12)) break;
                for (uint32_t k = 0; k < nl && r.ok; ++k) leaves->push_back(ReadValue(r));
            }
            d.tasks.push_back(std::move(t));
        }
    }
    uint32_t nr = r.U32();
    if (r.Count(nr, 8)) for (uint32_t i = 0; i < nr && r.ok; ++i) d.readyOrder.push_back(r.U64());
    if (!r.ok || r.Remaining() != 0) { error = "malformed snapshot"; return false; }
    out = std::move(d);
    return true;
}

std::string DescribeSnapshot(const SnapshotData& d) {
    std::string s = "snapshot of module '" + d.moduleId + "' instance '" + d.instanceId + "' scriptStateVersion=" +
                    std::to_string(d.scriptStateVersion) + " simTime=" + std::to_string(d.simTime) + "\n";
    auto val = [](const SavedValue& v) {
        switch (v.kind) {
            case SavedValue::Kind::Bool: return std::string(v.u ? "true" : "false");
            case SavedValue::Kind::Int: return std::to_string(v.i);
            case SavedValue::Kind::UInt: return std::to_string(v.u);
            case SavedValue::Kind::Float: case SavedValue::Kind::Double: return std::to_string(v.d);
            case SavedValue::Kind::String: return "\"" + v.s + "\"";
            case SavedValue::Kind::Enum: return v.s.empty() ? std::to_string(v.i) : v.s;
            case SavedValue::Kind::Handle: return "handle(" + v.s + ")";
            case SavedValue::Kind::Task: return "task(" + std::to_string(v.u) + ")";
            case SavedValue::Kind::Array: return "array(length " + std::to_string(v.u) + ")";
            case SavedValue::Kind::Struct: return "struct(" + std::to_string(v.items.size()) + " leaves)";
            default: return std::string("void");
        }
    };
    for (const auto& g : d.globals) s += "  global " + g.id + " : " + g.value.type + " = " + val(g.value) + "\n";
    for (const auto& t : d.tasks) {
        s += "  task " + std::to_string(t.id) + " parent=" + std::to_string(t.parent) + " " + t.function + " [" + TaskStateName(t.state) + "]";
        if (!t.continuation.empty()) s += " at '" + t.continuation + "'";
        s += "\n";
        for (const auto& f : t.fields) s += "      " + f.id + " = " + val(f.value) + "\n";
        for (const auto& c : t.defers) s += "      pending cleanup " + c + "\n";
    }
    return s;
}

// ---------------------------------------------------------------------------
// Slot <-> saved value
// ---------------------------------------------------------------------------
namespace {

bool SlotToSaved(Instance& inst, TypeId t, Slot s, SavedValue& out, std::string& err) {
    Instance::Impl& im = *inst.GetImpl();
    const Module& m = *im.module;
    const TypeDesc& d = m.types.Get(t);
    out = SavedValue();
    out.type = d.name;
    switch (d.kind) {
        case TypeKind::Void: out.kind = SavedValue::Kind::Void; return true;
        case TypeKind::Bool: out.kind = SavedValue::Kind::Bool; out.u = s.B() ? 1 : 0; return true;
        case TypeKind::Int: out.kind = SavedValue::Kind::Int; out.i = s.I(); return true;
        case TypeKind::UInt: out.kind = SavedValue::Kind::UInt; out.u = s.U(); return true;
        case TypeKind::Float:
            if (d.bits == 32) { out.kind = SavedValue::Kind::Float; out.d = static_cast<double>(s.F32()); }
            else { out.kind = SavedValue::Kind::Double; out.d = s.F64(); }
            return true;
        case TypeKind::String: out.kind = SavedValue::Kind::String; out.s = std::string(im.Str(s)); return true;
        case TypeKind::Enum: {
            out.kind = SavedValue::Kind::Enum;
            const TypeDesc& u = m.types.Get(d.underlying);
            int64_t v = u.kind == TypeKind::Int ? s.I() : static_cast<int64_t>(s.U());
            out.i = v;
            out.u = s.U();
            for (const auto& e : d.enumerators) if (e.value == v) { out.s = e.name; break; }
            return true;
        }
        case TypeKind::Handle: {
            out.kind = SavedValue::Kind::Handle;
            if (s.U() == 0) { out.u = 1; return true; }   // null is never routed through the host adapters (u = 1 marks it; older snapshots keep u = 0)
            const HandleTypeInfo* h = InstanceAccess::GetEngine(inst).Registry().FindHandle(d.name);
            if (!h || !h->toStable) { err = "handle type '" + d.name + "' has no persistence adapter"; return false; }
            if (!h->toStable(s.U(), out.s)) { err = "handle of type '" + d.name + "' cannot be persisted (no stable identity)"; return false; }
            out.u = 0;
            return true;
        }
        case TypeKind::Task: out.kind = SavedValue::Kind::Task; out.u = s.U(); return true;
        case TypeKind::DynArray: {
            out.kind = SavedValue::Kind::Array;
            const detail::ArrayBuf* ab = im.ArrGet(s);
            if (!ab) { if (s.bits != 0) { err = "invalid dynamic array handle"; return false; } out.u = 0; return true; }
            std::vector<StructLeaf> leaves;
            m.types.Leaves(d.elem, leaves);
            uint32_t stride = ab->stride;
            const size_t len = ab->length;
            if (stride != m.types.Slots(d.elem)) { err = "array element size mismatch"; return false; }
            out.u = len;
            out.items.reserve(len * leaves.size());
            for (size_t e = 0; e < len; ++e)
                for (const auto& lf : leaves) {
                    SavedValue item;
                    if (!SlotToSaved(inst, lf.type, ab->Get(e, lf.slot), item, err)) return false;
                    out.items.push_back(std::move(item));
                }
            return true;
        }
        default: err = "type '" + d.name + "' cannot be persisted"; return false;
    }
}

bool SavedToSlot(Instance& inst, TypeId t, const SavedValue& v, Slot& out, std::string& err) {
    Instance::Impl& im = *inst.GetImpl();
    const Module& m = *im.module;
    const TypeDesc& d = m.types.Get(t);
    if (v.type != d.name) { err = "type changed from '" + v.type + "' to '" + d.name + "'"; return false; }
    switch (d.kind) {
        case TypeKind::Void: out = Slot(); return true;
        case TypeKind::Bool: out = Slot::FromB(v.u != 0); return true;
        case TypeKind::Int: case TypeKind::UInt: {
            ScriptValue sv = d.kind == TypeKind::Int ? ScriptValue::Int(v.i) : ScriptValue::UInt(v.u);
            return detail::ValueToSlot(im, t, sv, out, err, true);
        }
        case TypeKind::Float: out = d.bits == 32 ? Slot::FromF32(static_cast<float>(v.d)) : Slot::FromF64(v.d); return true;
        case TypeKind::String:
            if (!im.Intern(v.s, out)) { err = "dynamic string limit exceeded while restoring"; return false; }
            return true;
        case TypeKind::Enum: {
            const TypeDesc& u = m.types.Get(d.underlying);
            int64_t val = v.i;
            if (!v.s.empty()) {
                bool found = false;
                for (const auto& e : d.enumerators) if (e.name == v.s) { val = e.value; found = true; break; }
                if (!found) {   // a host enum may rename enumerators or name a fallback (EnumTypeInfo::renames / fallback)
                    if (const EnumTypeInfo* ei = InstanceAccess::GetEngine(inst).Registry().FindEnum(d.name)) {
                        std::string target;
                        auto rn = ei->renames.find(v.s);
                        if (rn != ei->renames.end()) target = rn->second;
                        else if (!ei->fallback.empty()) target = ei->fallback;
                        for (const auto& e : d.enumerators) if (!target.empty() && e.name == target) { val = e.value; found = true; break; }
                    }
                }
                if (!found) { err = "enumerator '" + v.s + "' no longer exists in '" + d.name + "'"; return false; }
            }
            ScriptValue sv = u.kind == TypeKind::Int ? ScriptValue::Int(val) : ScriptValue::UInt(static_cast<uint64_t>(val));
            return detail::ValueToSlot(im, d.underlying, sv, out, err, true);
        }
        case TypeKind::Handle: {
            if (v.u == 1 && v.s.empty()) { out = Slot::FromU(0); return true; }
            const HandleTypeInfo* h = InstanceAccess::GetEngine(inst).Registry().FindHandle(d.name);
            uint64_t raw = 0;
            if (!h || !h->fromStable || !h->fromStable(v.s, raw)) { err = "handle '" + v.s + "' of type '" + d.name + "' could not be resolved"; return false; }
            out = Slot::FromU(raw);
            return true;
        }
        case TypeKind::Task: out = Slot::FromU(v.u); return true;
        case TypeKind::DynArray: {
            if (v.kind != SavedValue::Kind::Array) { err = "saved value is not an array"; return false; }
            std::vector<StructLeaf> leaves;
            m.types.Leaves(d.elem, leaves);
            uint32_t stride = m.types.Slots(d.elem);
            if (v.u == 0) { out = Slot(); return v.items.empty() || (err = "array length does not match its contents", false); }
            if (v.u > im.limits.maxArraySlots || v.items.size() != v.u * leaves.size()) { err = "array length does not match its contents"; return false; }
            if (!im.ArrAlloc(stride, static_cast<size_t>(v.u), out, err, false, detail::ArrLayoutOf(m, d.elem))) return false;
            detail::ArrayBuf* ab = im.ArrGet(out);
            for (size_t e = 0; e < v.u; ++e)
                for (size_t li = 0; li < leaves.size(); ++li) {
                    Slot x;
                    if (!SavedToSlot(inst, leaves[li].type, v.items[e * leaves.size() + li], x, err)) return false;
                    ab = im.ArrGet(out);
                    ab->Set(e, leaves[li].slot, x);
                }
            if (m.types.IsMap(t)) {   // entries are kept sorted by key: handles are re-resolved and enumerators renumbered on restore, so sort again
                const TypeKind kk = m.types.Get(m.types.Get(d.elem).fields[0].type).kind;
                if (kk == TypeKind::Handle || kk == TypeKind::Enum) {
                    const bool isSigned = kk == TypeKind::Enum && m.types.Get(m.types.Get(m.types.Get(d.elem).fields[0].type).underlying).kind == TypeKind::Int;
                    std::vector<size_t> order(static_cast<size_t>(v.u));
                    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
                    std::stable_sort(order.begin(), order.end(), [&](size_t x, size_t y) {
                        const Slot a = ab->Get(x, 0), b = ab->Get(y, 0);
                        return isSigned ? a.I() < b.I() : a.U() < b.U();
                    });
                    std::vector<unsigned char> sorted(ab->length * ab->ElemBytes());
                    for (size_t i = 0; i < order.size(); ++i) std::memcpy(sorted.data() + i * ab->ElemBytes(), ab->Elem(order[i]), ab->ElemBytes());
                    if (!sorted.empty()) std::memcpy(ab->Bytes(), sorted.data(), sorted.size());
                }
            }
            return true;
        }
        default: err = "type '" + d.name + "' cannot be restored"; return false;
    }
}
// A multi-slot value (struct, tuple, Option, Result) is saved leaf by leaf, like struct locals and globals.
bool SlotsToSaved(Instance& inst, TypeId t, const std::vector<Slot>& slots, std::vector<SavedValue>& out, std::string& err) {
    std::vector<StructLeaf> leaves;
    InstanceAccess::ImplRef(inst)->module->types.Leaves(t, leaves);
    out.clear();
    for (const auto& lf : leaves) {
        SavedValue v;
        if (lf.slot >= slots.size() || !SlotToSaved(inst, lf.type, slots[lf.slot], v, err)) { if (err.empty()) err = "multi-slot value is shorter than its type"; return false; }
        out.push_back(std::move(v));
    }
    return true;
}

bool SavedToSlots(Instance& inst, TypeId t, const std::vector<SavedValue>& in, std::vector<Slot>& out, std::string& err) {
    const Module& m = *InstanceAccess::ImplRef(inst)->module;
    std::vector<StructLeaf> leaves;
    m.types.Leaves(t, leaves);
    if (leaves.size() != in.size()) { err = "the saved value has " + std::to_string(in.size()) + " field(s), the type now has " + std::to_string(leaves.size()); return false; }
    out.assign(m.types.Slots(t), Slot());
    for (size_t i = 0; i < leaves.size(); ++i)
        if (!SavedToSlot(inst, leaves[i].type, in[i], out[leaves[i].slot], err)) return false;
    return true;
}


std::vector<SaveBlocker> ComputeBlockers(const Instance::Impl& im) {
    std::vector<SaveBlocker> out;
    for (const Task* tp : im.tasks.Sorted()) {
        const Task& t = *tp;
        if (t.state == TaskState::Completed || t.state == TaskState::Faulted || t.state == TaskState::Cancelled) continue;
        if (t.nativeIdx >= 0) {   // a pending native async operation: the registered save policy decides
            const NativeFunction* nf = im.natives[static_cast<size_t>(t.nativeIdx)];
            SaveBlocker b;
            b.taskId = t.id;
            b.function = "native:" + nf->signature;
            switch (nf->async->policy) {
                case AsyncSavePolicy::RejectSave: b.reason = "native operation '" + nf->name + "' is pending and has no save adapter (policy RejectSave)"; break;
                case AsyncSavePolicy::WaitForCompletion: b.reason = "waiting for native operation '" + nf->name + "' to complete (policy WaitForCompletion)"; break;
                case AsyncSavePolicy::SnapshotAndRestore:
                    if (!nf->async->capture) b.reason = "native operation '" + nf->name + "' declares SnapshotAndRestore but registers no capture function";
                    break;
                case AsyncSavePolicy::RestartOnLoad: break;
                case AsyncSavePolicy::CancelOnSave: break;   // cancelled at capture time, once nothing else blocks the save
            }
            if (!b.reason.empty()) out.push_back(std::move(b));
            continue;
        }
        const FunctionInfo& f = im.module->functions[t.func];
        if ((f.flags & kFnAsync) && !(f.flags & kFnSuspend)) {
            SaveBlocker b;
            b.taskId = t.id;
            b.function = f.stableId;
            b.reason = "async coroutine without 'suspend' must finish before the state can be saved";
            out.push_back(std::move(b));
        }
    }
    return out;
}

}  // namespace

// ---------------------------------------------------------------------------
// Capture
// ---------------------------------------------------------------------------
bool Instance::CaptureData(SnapshotData& out, std::vector<SaveBlocker>* blockersOut, std::string* error) {
    auto fail = [&](const std::string& m) { if (error) *error = m; return false; };
    Impl& im = *impl_;
    if (im.inPump) return fail("state can only be captured at a scheduler boundary, not from inside UpdateCoroutines");
    std::vector<SaveBlocker> blockers = ComputeBlockers(im);
    if (!blockers.empty()) {
        if (blockersOut) *blockersOut = blockers;
        return fail("save is blocked by " + std::to_string(blockers.size()) + " item(s); first: " + blockers[0].reason);
    }
    im.CancelNativeOpsForSave(*this);   // CancelOnSave: the cancellation becomes part of the state being captured
    const Module& m = *module_;
    SnapshotData d;
    d.moduleId = m.moduleId;
    d.scriptStateVersion = m.scriptStateVersion;
    d.sourceHash = m.sourceHash;
    d.registrySignature = m.registrySignature;
    d.instanceId = desc_.instanceId;
    d.ownerPersistentId = desc_.ownerPersistentId;
    d.simTime = simTime_;
    d.nextTaskId = im.nextTaskId;
    d.nextSeq = im.nextSeq;

    for (const auto& g : m.globals) {
        if (g.flags & (kGlobalTransient | kGlobalExtern | kGlobalConst)) continue;
        SavedGlobal sg;
        sg.id = g.stableId;
        std::string e;
        if (!SlotToSaved(*this, g.type, im.globals[g.slot], sg.value, e)) return fail("global '" + g.name + "': " + e);
        d.globals.push_back(std::move(sg));
    }

    for (const Task* tp : im.tasks.Sorted()) {
        const Task& t = *tp;
        if (t.nativeIdx >= 0) {   // a native async operation: only its logical request is saved (spec 13.4), never a host object
            const NativeFunction* nf = im.natives[static_cast<size_t>(t.nativeIdx)];
            const Impl::AsyncSig& sig = im.asyncSigs[static_cast<size_t>(t.nativeIdx)];
            const std::string who = "native operation " + std::to_string(t.id) + " (" + nf->name + ")";
            SavedTask st;
            st.id = t.id;
            st.parent = t.parent;
            st.function = "native:" + nf->signature;
            st.nativeSig = nf->signature;
            st.state = t.state;
            st.faultMessage = t.fault.message;
            st.opTypeId = nf->async->operationTypeId;
            st.opSchema = nf->async->schemaVersion;
            st.opPolicy = static_cast<uint8_t>(nf->async->policy);
            std::string e;
            if (t.hasResult) {
                st.hasResult = true;
                if (m.types.Slots(sig.ret) > 1) {   // a struct / Option / tuple result is saved leaf by leaf
                    std::vector<Slot> all{t.result};
                    all.insert(all.end(), t.resultRest.begin(), t.resultRest.end());
                    if (!SlotsToSaved(*this, sig.ret, all, st.resultLeaves, e)) return fail(who + " result: " + e);
                } else if (!SlotToSaved(*this, sig.ret, t.result, st.result, e)) return fail(who + " result: " + e);
            }
            if (t.state == TaskState::WaitingNative) {
                if (nf->async->policy == AsyncSavePolicy::RestartOnLoad) {
                    for (size_t i = 0; i < sig.params.size(); ++i) {
                        std::vector<Slot> buf(std::max<uint32_t>(m.types.Slots(sig.params[i]), 1));
                        SavedValue sv;
                        if (!detail::ValueToSlots(im, sig.params[i], t.request[i], buf.data(), e, true)) return fail(who + " argument " + std::to_string(i + 1) + ": " + e);
                        if (m.types.Get(sig.params[i]).kind == TypeKind::Struct) {   // an aggregate argument: one Struct value holding its leaves
                            sv.kind = SavedValue::Kind::Struct;
                            sv.type = m.types.Get(sig.params[i]).name;
                            if (!SlotsToSaved(*this, sig.params[i], buf, sv.items, e)) return fail(who + " argument " + std::to_string(i + 1) + ": " + e);
                        } else if (!SlotToSaved(*this, sig.params[i], buf[0], sv, e)) return fail(who + " argument " + std::to_string(i + 1) + ": " + e);
                        st.request.push_back(std::move(sv));
                    }
                } else if (nf->async->policy == AsyncSavePolicy::SnapshotAndRestore) {
                    NativeAsyncCall call;
                    call.instance = this; call.owner = im.owner; call.op = t.id; call.args = t.request;
                    std::string blob;
                    if (!nf->async->capture || !nf->async->capture(call, blob)) return fail(who + ": the host could not serialize the operation");
                    st.hasBlob = true;
                    st.blob = std::move(blob);
                } else {
                    return fail(who + " cannot be saved under its policy");   // ComputeBlockers reports these first
                }
            }
            d.tasks.push_back(std::move(st));
            continue;
        }
        const FunctionInfo& f = m.functions[t.func];
        SavedTask st;
        st.id = t.id;
        st.parent = t.parent;
        st.function = f.stableId;
        st.state = t.state;
        st.wait = t.wait;
        st.remaining = (t.state == TaskState::WaitingTimer || t.state == TaskState::WaitingFrames) ? im.RemainingOf(t) : 0;
        st.awaited = t.awaited;
        st.seq = t.seq;
        st.faultMessage = t.fault.message;
        std::string e;
        const bool terminal = t.state == TaskState::Completed || t.state == TaskState::Faulted || t.state == TaskState::Cancelled;
        if (t.state == TaskState::Queued) {
            for (size_t i = 0; i < f.params.size(); ++i) {
                SavedField sf;
                sf.id = "param:" + f.paramNames[i];
                if (!SlotToSaved(*this, f.params[i], t.ctx.stack[i], sf.value, e)) return fail("task " + std::to_string(t.id) + " (" + f.name + ") argument '" + f.paramNames[i] + "': " + e);
                st.fields.push_back(std::move(sf));
            }
        } else if (!terminal) {
            if (t.resume >= f.resumes.size()) return fail("task " + std::to_string(t.id) + " has no valid continuation");
            const ResumePoint& rp = f.resumes[t.resume];
            st.continuation = rp.id;
            for (const auto& lf : rp.live) {
                SavedField sf;
                sf.id = lf.id;
                if (!SlotToSaved(*this, lf.type, t.ctx.stack[lf.reg], sf.value, e)) return fail("task " + std::to_string(t.id) + " (" + f.name + ") field '" + lf.id + "': " + e);
                st.fields.push_back(std::move(sf));
            }
            for (const auto& dr : t.ctx.defers) {
                if (dr.cleanup >= f.cleanups.size()) return fail("task " + std::to_string(t.id) + " has an invalid cleanup record");
                st.defers.push_back(f.cleanups[dr.cleanup].id);
            }
            if (t.hasPending) {
                st.hasPending = true;
                st.pendingFault = t.pendingFault;
                if (t.pendingFaultKind == FaultKind::None && rp.hasDst) {
                    if (m.types.Slots(rp.resultType) > 1) {
                        std::vector<Slot> all{t.pending};
                        all.insert(all.end(), t.pendingRest.begin(), t.pendingRest.end());
                        if (!SlotsToSaved(*this, rp.resultType, all, st.pendingLeaves, e)) return fail("task " + std::to_string(t.id) + " pending result: " + e);
                    } else if (!SlotToSaved(*this, rp.resultType, t.pending, st.pending, e)) return fail("task " + std::to_string(t.id) + " pending result: " + e);
                }
            }
        }
        if (t.hasResult) {
            st.hasResult = true;
            if (m.types.Slots(f.ret) > 1) {
                std::vector<Slot> all{t.result};
                all.insert(all.end(), t.resultRest.begin(), t.resultRest.end());
                if (!SlotsToSaved(*this, f.ret, all, st.resultLeaves, e)) return fail("task " + std::to_string(t.id) + " result: " + e);
            } else if (!SlotToSaved(*this, f.ret, t.result, st.result, e)) return fail("task " + std::to_string(t.id) + " result: " + e);
        }
        d.tasks.push_back(std::move(st));
    }
    std::set<TaskId> seen;
    for (TaskId id : im.ready) {
        const Task* it = im.tasks.Find(id);
        if (!it) continue;
        TaskState s = it->state;
        if ((s == TaskState::Queued || s == TaskState::Ready) && seen.insert(id).second) d.readyOrder.push_back(id);
    }
    out = std::move(d);
    return true;
}

bool Instance::CaptureSnapshot(Snapshot& out, std::vector<SaveBlocker>* blockers, std::string* error) {
    SnapshotData d;
    if (!CaptureData(d, blockers, error)) return false;
    return EncodeSnapshot(d, out);
}

// ---------------------------------------------------------------------------
// Save tickets
// ---------------------------------------------------------------------------
void SaveTicket::OnReady(std::function<void(SaveTicket&)> callback) {
    if (state_ != State::Preparing) { callback(*this); return; }
    callbacks_.push_back(std::move(callback));
}
void SaveTicket::Notify() {
    std::vector<std::function<void(SaveTicket&)>> cbs;
    cbs.swap(callbacks_);
    for (auto& cb : cbs) cb(*this);
}
bool SaveTicket::TakeSnapshot(Snapshot& out, std::string& error) {
    if (state_ != State::Ready) { error = "the save ticket is not ready"; return false; }
    bool ok = instance_->CaptureSnapshot(out, nullptr, &error);
    if (ok) state_ = State::Taken;
    return ok;
}

std::shared_ptr<SaveTicket> Instance::BeginSavePreparation(const SaveOptions& options) {
    auto t = std::make_shared<SaveTicket>();
    t->instance_ = this;
    t->deadline_ = options.deadlineSeconds;
    t->blockers_ = ComputeBlockers(*impl_);
    t->state_ = t->blockers_.empty() ? SaveTicket::State::Ready : SaveTicket::State::Preparing;
    if (t->state_ == SaveTicket::State::Preparing) tickets_.push_back(t);
    return t;
}

void Instance::EvaluateTickets(double dt) {
    if (tickets_.empty()) return;
    std::vector<std::shared_ptr<SaveTicket>> pending;
    pending.swap(tickets_);
    for (auto& t : pending) {
        if (t->state_ != SaveTicket::State::Preparing) continue;
        t->elapsed_ += dt;
        t->blockers_ = ComputeBlockers(*impl_);
        if (t->blockers_.empty()) { t->state_ = SaveTicket::State::Ready; t->Notify(); }
        else if (t->deadline_ > 0 && t->elapsed_ >= t->deadline_) { t->state_ = SaveTicket::State::Failed; t->Notify(); }
        else tickets_.push_back(t);
    }
}

// ---------------------------------------------------------------------------
// Restore
// ---------------------------------------------------------------------------
RestoreResult Engine::RestoreInstance(std::shared_ptr<const Module> module, const Snapshot& snapshot, const RestoreOptions& options) {
    RestoreResult res;
    auto fail = [&](const std::string& m) { res.errors.push_back(m); };
    if (!module) { fail("null module"); return res; }
    SnapshotData data;
    std::string err;
    if (!DecodeSnapshot(snapshot, data, err)) { fail(err); return res; }
    if (data.moduleId != module->moduleId) {
        fail("snapshot belongs to module '" + data.moduleId + "' but the module is '" + module->moduleId + "'");
        return res;
    }
    // migration chain over logical data
    {
        std::vector<const MigrationStep*> chain;
        if (!migrations_.Plan(data.scriptStateVersion, module->scriptStateVersion, chain, err)) { fail(err); return res; }
        for (const MigrationStep* step : chain) {
            if (!step->apply || !step->apply(data, err)) {
                fail("migration '" + step->name + "' failed" + (err.empty() ? std::string() : ": " + err));
                return res;
            }
            data.scriptStateVersion = step->toVersion;
        }
    }
    InstanceDesc desc = options.desc;
    desc.instanceId = data.instanceId;
    desc.ownerPersistentId = data.ownerPersistentId;
    std::vector<std::string> createErrors;
    std::unique_ptr<Instance> inst = CreateInstance(module, desc, &createErrors);
    if (!inst) { for (auto& e : createErrors) fail(e); return res; }
    Instance::Impl& im = *InstanceAccess::ImplRef(*inst);
    // Restored arrays are not reachable from a root until the whole instance is assembled: keep the collector off.
    struct GcGuard { Instance::Impl& i; explicit GcGuard(Instance::Impl& x) : i(x) { i.gcInhibit = true; } ~GcGuard() { i.gcInhibit = false; } } gcGuard(im);
    const Module& m = *module;
    const size_t errorsBefore = res.errors.size();

    // globals
    for (const auto& sg : data.globals) {
        int32_t gi = m.FindGlobalById(sg.id);
        if (gi < 0) { fail("saved global '" + sg.id + "' no longer exists (register a migration that removes or renames it)"); continue; }
        const GlobalInfo& g = m.globals[static_cast<size_t>(gi)];
        if (g.flags & (kGlobalTransient | kGlobalExtern | kGlobalConst)) { fail("saved global '" + sg.id + "' is now transient/const/extern (register a migration that removes it)"); continue; }
        Slot s;
        std::string e;
        if (!SavedToSlot(*inst, g.type, sg.value, s, e)) { fail("global '" + sg.id + "': " + e); continue; }
        im.globals[g.slot] = s;
    }

    // tasks
    std::map<TaskId, std::unique_ptr<Task>> restored;
    TaskId maxId = 0;
    for (const auto& st : data.tasks) {
        maxId = std::max(maxId, st.id);
        const std::string who = "task " + std::to_string(st.id) + " (" + st.function + ")";
        if (restored.count(st.id)) { fail(who + ": duplicate task id"); continue; }
        if (!st.nativeSig.empty()) {   // a native async operation
            int32_t nidx = -1;
            for (size_t i = 0; i < im.natives.size(); ++i) if (im.natives[i] && im.natives[i]->signature == st.nativeSig) nidx = static_cast<int32_t>(i);
            if (nidx < 0 || !im.natives[static_cast<size_t>(nidx)]->async) { fail(who + ": the native operation is no longer registered as an async native used by the module"); continue; }
            const NativeFunction* nf = im.natives[static_cast<size_t>(nidx)];
            const Instance::Impl::AsyncSig& sig = im.asyncSigs[static_cast<size_t>(nidx)];
            const bool nterminal = st.state == TaskState::Completed || st.state == TaskState::Faulted || st.state == TaskState::Cancelled;
            if (!nterminal && st.state != TaskState::WaitingNative) { fail(who + ": invalid state for a native operation"); continue; }
            if (!nterminal && (st.opTypeId != nf->async->operationTypeId || st.opSchema != nf->async->schemaVersion)) {
                fail(who + ": the operation type or schema version changed since the save (type " + std::to_string(st.opTypeId) + "/v" + std::to_string(st.opSchema) +
                     ", now " + std::to_string(nf->async->operationTypeId) + "/v" + std::to_string(nf->async->schemaVersion) + ")");
                continue;
            }
            auto t = std::make_unique<Task>();
            t->id = st.id; t->parent = st.parent; t->func = detail::kNativeTaskFunc; t->nativeIdx = nidx;
            t->state = st.state; t->ctx.taskId = st.id; t->seq = st.seq;
            t->fault.message = st.faultMessage; t->fault.taskId = st.id;
            if (nterminal && st.state == TaskState::Faulted) t->fault.kind = FaultKind::NativeError;
            std::string e;
            if (st.hasResult) {
                if (!st.resultLeaves.empty()) {
                    std::vector<Slot> all;
                    if (!SavedToSlots(*inst, sig.ret, st.resultLeaves, all, e)) { fail(who + ": result: " + e); continue; }
                    t->result = all[0];
                    t->resultRest.assign(all.begin() + 1, all.end());
                } else if (!SavedToSlot(*inst, sig.ret, st.result, t->result, e)) { fail(who + ": result: " + e); continue; }
                t->hasResult = true;
            }
            if (st.state == TaskState::WaitingNative) {
                if (st.hasBlob) {
                    if (!nf->async->restore) { fail(who + ": the operation was saved by the host but no restore function is registered"); continue; }
                } else if (st.request.size() != sig.params.size()) { fail(who + ": the saved request has " + std::to_string(st.request.size()) + " argument(s), the operation takes " + std::to_string(sig.params.size())); continue; }
                bool ok = true;
                for (size_t i = 0; i < st.request.size() && ok; ++i) {
                    std::vector<Slot> buf;
                    ScriptValue v;
                    bool good;
                    if (m.types.Get(sig.params[i]).kind == TypeKind::Struct) {
                        good = st.request[i].kind == SavedValue::Kind::Struct && SavedToSlots(*inst, sig.params[i], st.request[i].items, buf, e);
                        if (!good && e.empty()) e = "the saved argument is not a struct value";
                    } else {
                        buf.assign(1, Slot());
                        good = SavedToSlot(*inst, sig.params[i], st.request[i], buf[0], e);
                    }
                    if (!good || !detail::SlotsToValue(im, sig.params[i], buf.data(), v)) { fail(who + ": argument " + std::to_string(i + 1) + ": " + e); ok = false; }
                    else t->request.push_back(std::move(v));
                }
                if (!ok) continue;
            }
            restored[st.id] = std::move(t);
            continue;
        }
        int32_t fidx = m.FindFunctionById(st.function);
        auto incompatible = [&](const std::string& why) {
            if (options.policy == IncompatibleTaskPolicy::CancelTask && st.defers.empty() && fidx >= 0) {
                auto t = std::make_unique<Task>();
                t->id = st.id; t->parent = st.parent; t->func = static_cast<uint32_t>(fidx);
                t->state = TaskState::Cancelled;
                t->ctx.taskId = st.id;
                restored[st.id] = std::move(t);
            } else fail(who + ": " + why);
        };
        if (fidx < 0) { fail(who + ": function no longer exists (register a migration that renames it)"); continue; }
        const FunctionInfo& f = m.functions[static_cast<size_t>(fidx)];
        auto t = std::make_unique<Task>();
        t->id = st.id; t->parent = st.parent; t->func = static_cast<uint32_t>(fidx);
        t->isSafe = (f.flags & kFnSafe) != 0;
        t->state = st.state;
        t->ctx.taskId = st.id;
        t->wait = st.wait; t->due = st.remaining; t->awaited = st.awaited; t->seq = st.seq;
        t->fault.message = st.faultMessage;
        t->fault.taskId = st.id;
        std::string e;
        const bool terminal = st.state == TaskState::Completed || st.state == TaskState::Faulted || st.state == TaskState::Cancelled;
        if (st.hasResult) {
            if (!st.resultLeaves.empty()) {
                std::vector<Slot> all;
                if (!SavedToSlots(*inst, f.ret, st.resultLeaves, all, e)) { incompatible("result: " + e); continue; }
                t->result = all[0];
                t->resultRest.assign(all.begin() + 1, all.end());
            } else if (!SavedToSlot(*inst, f.ret, st.result, t->result, e)) { incompatible("result: " + e); continue; }
            t->hasResult = true;
        }
        if (!terminal) {
            if (st.state == TaskState::Queued) {
                detail::PrepareCall(*inst, t->ctx, static_cast<uint32_t>(fidx), std::vector<Slot>(f.params.size()).data(), f.params.size());
                bool ok = st.fields.size() == f.params.size();
                if (!ok) { incompatible("the function's parameter list changed"); continue; }
                for (size_t i = 0; i < f.params.size() && ok; ++i) {
                    const SavedField* sf = nullptr;
                    for (const auto& x : st.fields) if (x.id == "param:" + f.paramNames[i]) sf = &x;
                    if (!sf || !SavedToSlot(*inst, f.params[i], sf->value, t->ctx.stack[i], e)) { incompatible("argument '" + f.paramNames[i] + "': " + (sf ? e : std::string("missing"))); ok = false; }
                }
                if (!ok) continue;
            } else {
                size_t ri = f.resumes.size();
                for (size_t i = 0; i < f.resumes.size(); ++i) if (f.resumes[i].id == st.continuation) { ri = i; break; }
                if (ri == f.resumes.size()) { incompatible("continuation '" + st.continuation + "' no longer exists (register a migration that renames it)"); continue; }
                const ResumePoint& rp = f.resumes[ri];
                detail::PrepareCall(*inst, t->ctx, static_cast<uint32_t>(fidx), std::vector<Slot>(f.params.size()).data(), f.params.size());
                bool ok = true;
                std::set<std::string> used;
                for (const auto& lf : rp.live) {
                    const SavedField* sf = nullptr;
                    for (const auto& x : st.fields) if (x.id == lf.id) sf = &x;
                    if (!sf) { incompatible("live field '" + lf.id + "' is missing from the snapshot (migration required)"); ok = false; break; }
                    if (!SavedToSlot(*inst, lf.type, sf->value, t->ctx.stack[lf.reg], e)) { incompatible("field '" + lf.id + "': " + e); ok = false; break; }
                    used.insert(lf.id);
                }
                if (!ok) continue;
                for (const auto& x : st.fields) if (!used.count(x.id)) { incompatible("saved field '" + x.id + "' no longer exists at this continuation (migration required)"); ok = false; break; }
                if (!ok) continue;
                t->ctx.frames[0].pc = rp.pc;
                t->resume = static_cast<uint32_t>(ri);
                for (const auto& cid : st.defers) {
                    size_t ci = f.cleanups.size();
                    for (size_t i = 0; i < f.cleanups.size(); ++i) if (f.cleanups[i].id == cid) { ci = i; break; }
                    if (ci == f.cleanups.size()) { fail(who + ": pending cleanup '" + cid + "' no longer exists"); ok = false; break; }
                    detail::DeferRec dr;
                    dr.frame = 0;
                    dr.cleanup = static_cast<uint32_t>(ci);
                    t->ctx.defers.push_back(dr);
                }
                if (!ok) continue;
                if (st.hasPending) {
                    t->hasPending = true;
                    if (!st.pendingFault.empty()) {
                        t->pendingFault = st.pendingFault;
                        bool cancelled = st.pendingFault.size() >= 13 && st.pendingFault.compare(st.pendingFault.size() - 13, 13, "was cancelled") == 0;
                        t->pendingFaultKind = cancelled ? FaultKind::AwaitedTaskCancelled : FaultKind::AwaitedTaskFaulted;
                    } else if (rp.hasDst) {
                        if (!st.pendingLeaves.empty()) {
                            std::vector<Slot> all;
                            if (!SavedToSlots(*inst, rp.resultType, st.pendingLeaves, all, e)) { fail(who + ": pending result: " + e); continue; }
                            t->pending = all[0];
                            t->pendingRest.assign(all.begin() + 1, all.end());
                        } else if (!SavedToSlot(*inst, rp.resultType, st.pending, t->pending, e)) { fail(who + ": pending result: " + e); continue; }
                    }
                }
                if (st.state == TaskState::Ready && !st.hasPending && st.wait != WaitKind::None) { /* woken timer: no value */ }
            }
        }
        restored[st.id] = std::move(t);
    }

    // relations, queue
    std::vector<Task*> waitingOnTask;
    for (auto& kv : restored) {
        Task& t = *kv.second;
        if (t.parent != 0) {
            auto p = restored.find(t.parent);
            if (p == restored.end()) { fail("task " + std::to_string(t.id) + ": parent task " + std::to_string(t.parent) + " is missing"); continue; }
            p->second->children.push_back(t.id);
        }
        if (t.state == TaskState::WaitingTask) waitingOnTask.push_back(&t);
    }
    std::sort(waitingOnTask.begin(), waitingOnTask.end(), [](const Task* a, const Task* b) { return a->seq < b->seq; });
    for (Task* w : waitingOnTask) {
        if (w->wait == WaitKind::Any) {   // race: the handles live in the saved registers
            const ResumePoint& rp = m.functions[w->func].resumes[w->resume];
            for (uint32_t i = 0; i < rp.anyCount; ++i) {
                TaskId id = w->ctx.stack[static_cast<size_t>(rp.anyBase) + i].U();
                auto a = restored.find(id);
                if (a == restored.end()) { fail("task " + std::to_string(w->id) + " awaits missing task " + std::to_string(id)); break; }
                a->second->waiters.push_back(w->id);
            }
            continue;
        }
        auto a = restored.find(w->awaited);
        if (a == restored.end()) { fail("task " + std::to_string(w->id) + " awaits missing task " + std::to_string(w->awaited)); continue; }
        a->second->waiters.push_back(w->id);
    }
    std::vector<TaskId> ready;
    std::set<TaskId> inReady;
    for (TaskId id : data.readyOrder) {
        auto it = restored.find(id);
        if (it == restored.end()) continue;   // dropped by CancelTask policy
        if (it->second->state != TaskState::Queued && it->second->state != TaskState::Ready) continue;
        if (inReady.insert(id).second) ready.push_back(id);
    }
    for (auto& kv : restored)
        if ((kv.second->state == TaskState::Queued || kv.second->state == TaskState::Ready) && !inReady.count(kv.first))
            fail("task " + std::to_string(kv.first) + " is runnable but missing from the ready queue");

    if (res.errors.size() != errorsBefore) return res;   // nothing is published on failure

    im.tasks.Clear();
    for (auto& kv : restored) im.tasks.Adopt(std::move(kv.second));
    im.RebuildTimers();
    im.activeTasks = 0;
    for (const Task* tp : im.tasks.Sorted()) {
        const Task& t = *tp;
        if (t.state != TaskState::Completed && t.state != TaskState::Faulted && t.state != TaskState::Cancelled) ++im.activeTasks;
        if (t.parent == 0 && (t.state == TaskState::Completed || t.state == TaskState::Faulted || t.state == TaskState::Cancelled))
            im.finishedRoot.push_back(t.id);
    }
    im.ready = std::move(ready);
    im.nextTaskId = std::max<TaskId>(data.nextTaskId, maxId + 1);
    im.nextSeq = data.nextSeq;
    InstanceAccess::SimTime(*inst) = data.simTime;
    InstanceAccess::Started(*inst) = true;   // restored instances never re-run OnStart
    // Reconnect the pending native operations (policy decided when the state was saved): the host restores its work from the
    // saved logical request, or starts the idempotent request again. Completion may even happen inside these callbacks.
    for (const auto& st : data.tasks) {
        if (st.nativeSig.empty() || st.state != TaskState::WaitingNative) continue;
        Task* t = im.FindTask(st.id);
        if (!t) continue;
        const NativeFunction* nf = im.natives[static_cast<size_t>(t->nativeIdx)];
        NativeAsyncCall call;
        call.instance = inst.get(); call.owner = im.owner; call.op = st.id; call.args = t->request;
        if (st.hasBlob) nf->async->restore(call, st.blob);
        else nf->async->start(call);
        if (call.failed) {
            fail("task " + std::to_string(st.id) + " (" + nf->name + "): the host could not reconnect the operation: " + call.error);
            return res;
        }
    }
    if (options.invokeAfterRestore && im.onAfterRestore >= 0) {
        inst->CallValues("OnAfterRestore", {});
    }
    res.ok = true;
    res.instance = std::move(inst);
    return res;
}

}  // namespace rscript
