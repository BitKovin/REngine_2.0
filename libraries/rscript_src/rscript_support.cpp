// rscript_support.cpp - diagnostics, paths, hashing, type table, registry, migrations.
#ifndef RSCRIPT_INTERNAL
#define RSCRIPT_INTERNAL
#endif
#include "../rscript.h"

#include <cctype>

#include <cstdio>

namespace rscript {

// ---------------------------------------------------------------------------
// Diagnostic codes
// ---------------------------------------------------------------------------
const char* DiagCodeName(DiagCode code) {
    switch (code) {
#define RSCRIPT_X(name, value) case DiagCode::name: return #name;
        RSCRIPT_DIAG_CODES(RSCRIPT_X)
#undef RSCRIPT_X
        default: return "None";
    }
}

std::string DiagCodeString(DiagCode code) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "RS%04u", static_cast<unsigned>(code));
    return buf;
}

std::string FormatDiagnostic(const Diagnostic& d) {
    std::string out;
    out += d.file.empty() ? std::string("<input>") : d.file;
    if (d.line) out += ":" + std::to_string(d.line) + ":" + std::to_string(d.column);
    out += ": ";
    out += d.severity == Severity::Error ? "error" : (d.severity == Severity::Warning ? "warning" : "note");
    out += " " + DiagCodeString(d.code) + ": " + d.message;
    for (const auto& n : d.notes) out += "\n    note: " + n;
    for (const auto& t : d.trace) out += "\n    " + t;
    return out;
}

const char* FaultKindName(FaultKind k) {
    switch (k) {
        case FaultKind::None: return "None";
        case FaultKind::IntegerOverflow: return "IntegerOverflow";
        case FaultKind::DivideByZero: return "DivideByZero";
        case FaultKind::InvalidShift: return "InvalidShift";
        case FaultKind::InvalidConversion: return "InvalidConversion";
        case FaultKind::StackOverflow: return "StackOverflow";
        case FaultKind::CallDepth: return "CallDepth";
        case FaultKind::BudgetExceeded: return "BudgetExceeded";
        case FaultKind::OutOfMemory: return "OutOfMemory";
        case FaultKind::NativeError: return "NativeError";
        case FaultKind::AwaitedTaskFaulted: return "AwaitedTaskFaulted";
        case FaultKind::AwaitedTaskCancelled: return "AwaitedTaskCancelled";
        case FaultKind::TaskReleased: return "TaskReleased";
        case FaultKind::InvalidArgument: return "InvalidArgument";
        case FaultKind::Trap: return "Trap";
        case FaultKind::InvalidBytecode: return "InvalidBytecode";
        case FaultKind::InvalidState: return "InvalidState";
        case FaultKind::MissingNative: return "MissingNative";
        case FaultKind::TaskLimit: return "TaskLimit";
        case FaultKind::IndexOutOfRange: return "IndexOutOfRange";
        case FaultKind::KeyNotFound: return "KeyNotFound";
    }
    return "Unknown";
}

std::string FormatFault(const Fault& f) {
    std::string out = std::string("fault ") + FaultKindName(f.kind) + ": " + f.message;
    if (!f.function.empty()) {
        out += " in " + f.function;
        if (f.line) out += " (" + f.file + ":" + std::to_string(f.line) + ":" + std::to_string(f.column) + ")";
    }
    if (f.taskId) out += " [task " + std::to_string(f.taskId) + "]";
    for (const auto& s : f.callStack) out += "\n    at " + s;
    return out;
}

const char* TaskStateName(TaskState s) {
    switch (s) {
        case TaskState::Queued: return "Queued";
        case TaskState::Running: return "Running";
        case TaskState::WaitingTimer: return "WaitingOnTimer";
        case TaskState::WaitingFrames: return "WaitingOnFrames";
        case TaskState::WaitingTask: return "WaitingOnTask";
        case TaskState::Ready: return "ReadyToResume";
        case TaskState::Completed: return "Completed";
        case TaskState::Faulted: return "Faulted";
        case TaskState::Cancelled: return "Cancelled";
        case TaskState::WaitingNative: return "WaitingOnNative";
    }
    return "Unknown";
}

// Opcode names must mirror enum class Op exactly.
#define RSCRIPT_NAMES(NAME) #NAME "_I8", #NAME "_I16", #NAME "_I32", #NAME "_I64", #NAME "_U8", #NAME "_U16", \
                            #NAME "_U32", #NAME "_U64", #NAME "_F32", #NAME "_F64",
static const char* const kOpNames[] = {
    "Nop", "Mov", "LoadK", "LoadI", "LoadStr", "LoadG", "StoreG", "LoadX", "StoreX", "Jmp", "JmpF", "JmpT", "Cvt",
    RSCRIPT_NAMES(Add) RSCRIPT_NAMES(Sub) RSCRIPT_NAMES(Mul) RSCRIPT_NAMES(Div) RSCRIPT_NAMES(Mod)
    RSCRIPT_NAMES(Neg) RSCRIPT_NAMES(BNot) RSCRIPT_NAMES(Shl) RSCRIPT_NAMES(Shr)
    RSCRIPT_NAMES(Eq) RSCRIPT_NAMES(Ne) RSCRIPT_NAMES(Lt) RSCRIPT_NAMES(Le)
    RSCRIPT_NAMES(AddK) RSCRIPT_NAMES(JEq) RSCRIPT_NAMES(JNe) RSCRIPT_NAMES(JLt) RSCRIPT_NAMES(JLe) RSCRIPT_NAMES(JNLt) RSCRIPT_NAMES(JNLe) RSCRIPT_NAMES(IncJLt)
    RSCRIPT_NAMES(MulK) RSCRIPT_NAMES(DivK) RSCRIPT_NAMES(ModK) "BAndK", "BOrK", "BXorK", "FAddK", "FSubK", "FMulK", "FDivK",
    "JEqK", "JNeK", "JLtKS", "JLeKS", "JGtKS", "JGeKS", "JLtKU", "JLeKU", "JGtKU", "JGeKU",
    "FJLtK", "FJLeK", "FJGtK", "FJGeK", "FJNLtK", "FJNLeK", "FJNGtK", "FJNGeK",
    "BAnd", "BOr", "BXor", "Not", "Concat", "EqStr", "NeStr",
    "Call", "CallN", "Ret", "RetN", "RetV", "IdxMul", "LdIdx", "StIdx", "LdGIdx", "StGIdx", "ArrOff", "ArrLd", "ArrSt", "ArrLen", "ArrCopy", "ArrAdd", "ArrRemove", "ArrClear", "ArrResize", "ArrReserve", "ArrGet", "ArrPut", "ArrLdF", "ArrStF", "ArrLdN", "ArrStN", "SpanIdx", "SpanFill", "SpanCopy", "SpanSlice", "VAdd", "VSub", "VMul", "VDiv", "VAddK", "VSubK", "VMulK", "VDivK", "MovN", "ConcatN", "LdGA", "StGA", "LdRA", "StRA", "ArrFree", "Spawn", "StartNative", "AwaitTime", "AwaitFrames", "AwaitTask", "AwaitCall", "AwaitAny", "CancelAll",
    "DeferPush", "DeferRun", "DeferEnd", "Trap", "ArrAlgo"};
#undef RSCRIPT_NAMES
static_assert(sizeof(kOpNames) / sizeof(kOpNames[0]) == static_cast<size_t>(Op::OpCount),
              "kOpNames must match enum class Op");

const char* OpName(Op op) {
    uint16_t v = static_cast<uint16_t>(op);
    return v < static_cast<uint16_t>(Op::OpCount) ? kOpNames[v] : "<invalid>";
}

// ---------------------------------------------------------------------------
// Hashing, paths
// ---------------------------------------------------------------------------
uint64_t HashBytes(const void* data, size_t size, uint64_t seed) {
    const unsigned char* p = static_cast<const unsigned char*>(data);
    uint64_t h = seed;
    for (size_t i = 0; i < size; ++i) {
        h ^= p[i];
        h *= 0x100000001b3ull;
    }
    return h;
}
uint64_t HashString(std::string_view s) { return HashBytes(s.data(), s.size()); }

std::string NormalizePath(const std::string& path) {
    std::vector<std::string> parts;
    std::string cur;
    auto flush = [&]() {
        if (cur.empty() || cur == ".") { cur.clear(); return; }
        if (cur == "..") {
            if (!parts.empty() && parts.back() != "..") parts.pop_back();
            else parts.push_back("..");
        } else parts.push_back(cur);
        cur.clear();
    };
    for (char c : path) {
        if (c == '/' || c == '\\') flush();
        else cur.push_back(c);
    }
    flush();
    std::string out;
    for (size_t i = 0; i < parts.size(); ++i) { if (i) out += "/"; out += parts[i]; }
    return out;
}
std::string DirectoryOf(const std::string& path) {
    size_t p = path.find_last_of("/\\");
    return p == std::string::npos ? std::string() : path.substr(0, p);
}
std::string JoinPath(const std::string& dir, const std::string& rel) {
    if (dir.empty()) return NormalizePath(rel);
    return NormalizePath(dir + "/" + rel);
}

void MemoryIncludeResolver::Add(const std::string& path, const std::string& text) {
    files_[NormalizePath(path)] = text;
}
bool MemoryIncludeResolver::Resolve(const IncludeRequest& request, SourceFile& out, std::vector<std::string>& attempted) {
    std::vector<std::string> candidates;
    if (!request.angled) {
        candidates.push_back(JoinPath(DirectoryOf(request.includingPath), request.name));
        for (const auto& p : includePaths) candidates.push_back(JoinPath(p, request.name));
    } else {
        for (const auto& p : libraryRoots) candidates.push_back(JoinPath(p, request.name));
    }
    for (const auto& c : candidates) {
        attempted.push_back(c);
        auto it = files_.find(c);
        if (it != files_.end()) { out.path = c; out.text = it->second; return true; }
    }
    return false;
}

// ---------------------------------------------------------------------------
// DiagSink
// ---------------------------------------------------------------------------
namespace detail {

uint32_t DiagSink::AddFile(const std::string& path) {
    files.push_back(path);
    return static_cast<uint32_t>(files.size() - 1);
}

void DiagSink::Report(Severity sev, DiagCode code, const SourceLoc& loc, std::string message,
                      std::vector<std::string> notes) {
    Diagnostic d;
    d.severity = sev;
    d.code = code;
    d.message = std::move(message);
    d.file = FileName(loc.source);
    d.line = loc.line;
    d.column = loc.col;
    d.notes = std::move(notes);
    uint32_t e = loc.expansion;
    uint32_t guard = 0;
    while (e != 0 && e < expansions.size() && guard++ < 64) {
        const ExpansionRecord& r = expansions[e];
        d.trace.push_back("in expansion of macro '" + r.macro + "' (defined at " + FileName(r.defLoc.source) + ":" +
                          std::to_string(r.defLoc.line) + ", used at " + FileName(r.useLoc.source) + ":" +
                          std::to_string(r.useLoc.line) + ")");
        e = r.parent;
    }
    if (sev == Severity::Error) ++errors;
    diags.push_back(std::move(d));
}

std::string FormatFloat(double v) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.9g", v);
    return buf;
}

std::string CanonicalSignature(const std::string& name, const std::vector<std::string>& params, const std::string& ret) {
    std::string s = name + "(";
    for (size_t i = 0; i < params.size(); ++i) { if (i) s += ","; s += params[i]; }
    s += ")->" + ret;
    return s;
}

bool IsValidUtf8(const std::string& s) {
    size_t i = 0, n = s.size();
    while (i < n) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) { ++i; continue; }
        int len = 0;
        uint32_t cp = 0;
        if ((c & 0xE0) == 0xC0) { len = 2; cp = c & 0x1F; }
        else if ((c & 0xF0) == 0xE0) { len = 3; cp = c & 0x0F; }
        else if ((c & 0xF8) == 0xF0) { len = 4; cp = c & 0x07; }
        else return false;
        if (i + static_cast<size_t>(len) > n) return false;
        for (int k = 1; k < len; ++k) {
            unsigned char cc = static_cast<unsigned char>(s[i + static_cast<size_t>(k)]);
            if ((cc & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (cc & 0x3F);
        }
        if ((len == 2 && cp < 0x80) || (len == 3 && cp < 0x800) || (len == 4 && cp < 0x10000)) return false;
        if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
        i += static_cast<size_t>(len);
    }
    return true;
}

}  // namespace detail

// ---------------------------------------------------------------------------
// TypeTable
// ---------------------------------------------------------------------------
TypeTable::TypeTable() {
    auto add = [&](TypeKind k, uint8_t bits, const char* name) {
        TypeDesc d;
        d.kind = k;
        d.bits = bits;
        d.name = name;
        types.push_back(std::move(d));
    };
    add(TypeKind::Void, 0, "void");
    add(TypeKind::Bool, 1, "bool");
    add(TypeKind::Int, 8, "int8");
    add(TypeKind::Int, 16, "int16");
    add(TypeKind::Int, 32, "int32");
    add(TypeKind::Int, 64, "int64");
    add(TypeKind::UInt, 8, "uint8");
    add(TypeKind::UInt, 16, "uint16");
    add(TypeKind::UInt, 32, "uint32");
    add(TypeKind::UInt, 64, "uint64");
    add(TypeKind::Float, 32, "float");
    add(TypeKind::Float, 64, "double");
    add(TypeKind::String, 0, "string");
    add(TypeKind::IntLit, 0, "<integer literal>");
    add(TypeKind::FloatLit, 0, "<float literal>");
    add(TypeKind::Error, 0, "<error>");
    add(TypeKind::VariantLit, 0, "<None/Some/Ok/Error>");
}

TypeId TypeTable::Find(const std::string& canonicalName) const {
    for (size_t i = 0; i < types.size(); ++i)
        if (i != tid::IntLit && i != tid::FloatLit && i != tid::Error && i != tid::VariantLit && types[i].name == canonicalName)
            return static_cast<TypeId>(i);
    return tid::Error;
}
TypeId TypeTable::AddHandle(const std::string& name) {
    TypeId f = Find(name);
    if (f != tid::Error) return f;
    TypeDesc d;
    d.kind = TypeKind::Handle;
    d.bits = 64;
    d.name = name;
    types.push_back(std::move(d));
    return static_cast<TypeId>(types.size() - 1);
}
TypeId TypeTable::AddCallback() {
    TypeId f = Find("$callback");
    if (f != tid::Error) return f;
    TypeDesc d;
    d.kind = TypeKind::Callback;
    d.bits = 64;
    d.name = "$callback";
    types.push_back(std::move(d));
    return static_cast<TypeId>(types.size() - 1);
}
bool TypeTable::IsHandleBase(TypeId base, TypeId derived) const {
    if (Get(base).kind != TypeKind::Handle || Get(derived).kind != TypeKind::Handle) return false;
    for (TypeId t = derived, guard = 0; t != tid::Error && guard < 64; t = Get(t).base, ++guard)
        if (t == base) return true;
    return false;
}
TypeId TypeTable::HandleRoot(TypeId t) const {
    TypeId root = t;
    for (TypeId cur = t, guard = 0; cur != tid::Error && guard < 64; cur = Get(cur).base, ++guard) root = cur;
    return root;
}
TypeId TypeTable::AddEnum(const std::string& name, TypeId underlying, bool flags, std::vector<EnumValue> values) {
    TypeDesc d;
    d.kind = TypeKind::Enum;
    d.name = name;
    d.underlying = underlying;
    d.bits = types[underlying].bits;
    d.flags = flags;
    d.enumerators = std::move(values);
    types.push_back(std::move(d));
    return static_cast<TypeId>(types.size() - 1);
}
TypeId TypeTable::TaskOf(TypeId elem) {
    std::string name = "Task<" + types[elem].name + ">";
    TypeId f = Find(name);
    if (f != tid::Error) return f;
    TypeDesc d;
    d.kind = TypeKind::Task;
    d.bits = 64;
    d.name = name;
    d.elem = elem;
    types.push_back(std::move(d));
    return static_cast<TypeId>(types.size() - 1);
}
TypeId TypeTable::AddStruct(const std::string& name, std::vector<StructField> fields) {
    TypeDesc d;
    d.kind = TypeKind::Struct;
    d.bits = 64;
    d.name = name;
    uint32_t off = 0;
    for (auto& f : fields) {
        f.slot = off;
        off += Get(f.type).slots;
    }
    d.slots = off == 0 ? 1 : off;
    d.fields = std::move(fields);
    types.push_back(std::move(d));
    return static_cast<TypeId>(types.size() - 1);
}
TypeId TypeTable::DynArrayOf(TypeId elem) {
    std::string name = Get(elem).name + "[]";
    TypeId f = Find(name);
    if (f != tid::Error) return f;
    TypeDesc d;
    d.kind = TypeKind::DynArray;
    d.bits = 64;
    d.name = name;
    d.elem = elem;
    types.push_back(std::move(d));
    return static_cast<TypeId>(types.size() - 1);
}
TypeId TypeTable::MapOf(TypeId key, TypeId value) {
    const std::string name = "Map<" + Get(key).name + ", " + Get(value).name + ">";
    TypeId f = Find(name);
    if (f != tid::Error) return f;
    std::vector<StructField> fields(2);
    fields[0].name = "key";
    fields[0].type = key;
    fields[1].name = "value";
    fields[1].type = value;
    const TypeId entry = AddStruct(name + ".Entry", std::move(fields));
    TypeDesc d;
    d.kind = TypeKind::DynArray;
    d.bits = 64;
    d.name = name;
    d.elem = entry;
    types.push_back(std::move(d));
    return static_cast<TypeId>(types.size() - 1);
}
TypeId TypeTable::ArrayOf(TypeId elem, uint32_t count) {
    std::string name = Get(elem).name + "[" + std::to_string(count) + "]";
    TypeId f = Find(name);
    if (f != tid::Error) return f;
    TypeDesc d;
    d.kind = TypeKind::Array;
    d.bits = 64;
    d.name = name;
    d.elem = elem;
    d.count = count;
    d.slots = Get(elem).slots * count;
    types.push_back(std::move(d));
    return static_cast<TypeId>(types.size() - 1);
}
void TypeTable::Leaves(TypeId t, std::vector<StructLeaf>& out, const std::string& prefix, uint32_t base) const {
    const TypeDesc& d = Get(t);
    if (d.kind == TypeKind::Array) {
        uint32_t es = Get(d.elem).slots;
        for (uint32_t i = 0; i < d.count; ++i) Leaves(d.elem, out, prefix + "[" + std::to_string(i) + "]", base + i * es);
        return;
    }
    if (d.kind != TypeKind::Struct) {
        StructLeaf l;
        l.path = prefix;
        l.type = t;
        l.slot = base;
        out.push_back(std::move(l));
        return;
    }
    for (const auto& f : d.fields) Leaves(f.type, out, prefix.empty() ? f.name : prefix + "." + f.name, base + f.slot);
}
bool TypeTable::IsSpan(TypeId t) const {
    const TypeDesc& d = Get(t);
    return d.kind == TypeKind::Struct && (d.name.compare(0, 5, "Span<") == 0 || d.name.compare(0, 13, "ReadOnlySpan<") == 0);
}
bool TypeTable::IsEqualityComparable(TypeId t) const {
    const TypeDesc& d = Get(t);
    switch (d.kind) {
        case TypeKind::Bool: case TypeKind::Int: case TypeKind::UInt: case TypeKind::Float: case TypeKind::String:
        case TypeKind::Enum: case TypeKind::Handle: case TypeKind::Task: return true;
        case TypeKind::Struct:
            if (IsSpan(t)) return false;
            for (const auto& f : d.fields) if (!IsEqualityComparable(f.type)) return false;
            return true;
        case TypeKind::Array: case TypeKind::DynArray: return IsEqualityComparable(d.elem);   // same length and equal elements
        default: return false;
    }
}
bool TypeTable::IsPersistable(TypeId t) const {
    const TypeDesc& d = Get(t);
    switch (d.kind) {
        case TypeKind::Array: case TypeKind::DynArray: return IsPersistable(d.elem);
        case TypeKind::Struct:
            if (IsSpan(t)) return false;   // a span views a heap array that is not part of the saved state
            for (const auto& f : d.fields) if (!IsPersistable(f.type)) return false;
            return true;
        case TypeKind::Bool: case TypeKind::Int: case TypeKind::UInt: case TypeKind::Float:
        case TypeKind::String: case TypeKind::Enum: return true;
        case TypeKind::Handle: return d.persistable;
        case TypeKind::Task: return d.elem == tid::Void || IsPersistable(d.elem);
        default: return false;
    }
}
bool TypeTable::IsSendable(TypeId t) const {
    const TypeDesc& d = Get(t);
    switch (d.kind) {
        case TypeKind::Array: return IsSendable(d.elem);
        case TypeKind::Struct:
            if (IsSpan(t)) return false;
            for (const auto& f : d.fields) if (!IsSendable(f.type)) return false;
            return true;
        case TypeKind::Bool: case TypeKind::Int: case TypeKind::UInt: case TypeKind::Float:
        case TypeKind::String: case TypeKind::Enum: return true;
        case TypeKind::Handle: return d.sendable;
        default: return false;
    }
}

// ---------------------------------------------------------------------------
// Module lookups
// ---------------------------------------------------------------------------
void Module::BuildIndex() {
    functionById_.clear();
    functionsByName_.clear();
    globalByName_.clear();
    globalById_.clear();
    literals_ = detail::StrTable();
    for (size_t i = 0; i < strings.size(); ++i) {
        const uint32_t hash = detail::StrTable::Hash(strings[i]);
        if (literals_.Find(strings[i], hash, strings) == UINT32_MAX) literals_.Insert(static_cast<uint32_t>(i), hash);
    }
    arrayLayouts_.assign(types.types.size(), detail::ArrayLayout());
    for (const TypeDesc& t : types.types) {
        if (t.kind != TypeKind::DynArray || t.elem >= types.types.size()) continue;
        detail::ArrayLayout& l = arrayLayouts_[t.elem];
        if (l.stride != 0) continue;
        std::vector<StructLeaf> leaves;
        types.Leaves(t.elem, leaves);
        l.stride = types.Slots(t.elem);
        l.isSigned.assign(l.stride, 0);
        uint32_t width = leaves.empty() ? 8 : 1;
        for (const StructLeaf& leaf : leaves) {
            TypeId lt = leaf.type;
            if (types.Get(lt).kind == TypeKind::Enum) lt = types.Get(lt).underlying;
            const bool byte = lt == tid::Bool || lt == tid::I8 || lt == tid::U8;
            const bool small = byte || lt == tid::I16 || lt == tid::U16 || lt == tid::I32 || lt == tid::U32 || lt == tid::F32;
            width = std::max(width, byte ? 1u : small ? 4u : 8u);
            if (leaf.slot < l.stride) l.isSigned[leaf.slot] = lt >= tid::I8 && lt <= tid::I64;
        }
        l.width = width;
    }
    for (size_t i = 0; i < functions.size(); ++i) {
        functionById_[functions[i].stableId] = static_cast<int32_t>(i);
        if (!(functions[i].flags & kFnInternal)) functionsByName_[functions[i].name].push_back(static_cast<int32_t>(i));
    }
    for (size_t i = 0; i < globals.size(); ++i) {
        globalByName_[globals[i].name] = static_cast<int32_t>(i);
        globalById_[globals[i].stableId] = static_cast<int32_t>(i);
    }
}
int32_t Module::FindFunctionById(std::string_view id) const {
    auto it = functionById_.find(id);
    return it == functionById_.end() ? -1 : it->second;
}
std::vector<int32_t> Module::FindFunctionsByName(const std::string& name) const {
    auto it = functionsByName_.find(name);
    return it == functionsByName_.end() ? std::vector<int32_t>() : it->second;
}
int32_t Module::FindGlobal(const std::string& name) const {
    auto it = globalByName_.find(name);
    return it == globalByName_.end() ? -1 : it->second;
}
int32_t Module::FindGlobalById(const std::string& id) const {
    auto it = globalById_.find(id);
    return it == globalById_.end() ? -1 : it->second;
}

// ---------------------------------------------------------------------------
// NativeRegistry
// ---------------------------------------------------------------------------
uint64_t NativeRegistry::Signature() const {
    std::vector<std::string> items;
    for (const auto& n : natives) {
        items.push_back("fn:" + n.signature + ":" + std::to_string(static_cast<int>(n.info.domain)) + ":" +
                        std::to_string(n.info.effects) + (n.info.pure ? ":p" : ":-") +
                        (n.async ? ":async:" + std::to_string(n.async->operationTypeId) + ":" + std::to_string(n.async->schemaVersion) + ":" +
                                       std::to_string(static_cast<int>(n.async->policy)) : std::string()));
    }
    for (const auto& h : handles)
        items.push_back("handle:" + h.name + (h.persistable ? ":persist" : ":-") + (h.sendable ? ":send" : ":-") + ":base=" + h.base + ":family=" + h.family + ":member=" + h.member);
    for (const auto& e : externs) items.push_back("extern:" + e.name + ":" + e.type + (e.write ? ":rw" : ":ro"));
    for (const auto& st : structs) {
        std::string t = "struct:" + st.name;
        for (const auto& f : st.fields) t += ":" + f.name + "=" + f.type;
        items.push_back(std::move(t));
    }
    for (const auto& en : enums) {
        std::string t = "enum:" + en.name + ":" + en.underlying + (en.flags ? ":flags" : ":-");
        for (const auto& v : en.enumerators) t += ":" + v.name + "=" + std::to_string(v.value);
        items.push_back(std::move(t));
    }
    std::sort(items.begin(), items.end());
    uint64_t h = 0xcbf29ce484222325ull;
    for (const auto& s : items) {
        h = HashBytes(s.data(), s.size(), h);
        h = HashBytes("\n", 1, h);
    }
    return h;
}
const NativeFunction* NativeRegistry::FindBySignature(const std::string& signature) const {
    for (const auto& n : natives) if (n.signature == signature) return &n;
    return nullptr;
}
const HandleTypeInfo* NativeRegistry::FindHandle(const std::string& name) const {
    for (const auto& h : handles) if (h.name == name) return &h;
    return nullptr;
}
const HandleTypeInfo* NativeRegistry::FindHandleByKey(const void* key) const {
    for (const auto& h : handles) if (h.cppKey == key && key) return &h;
    return nullptr;
}
const ExternGlobalInfo* NativeRegistry::FindExtern(const std::string& name) const {
    for (const auto& e : externs) if (e.name == name) return &e;
    return nullptr;
}
const StructTypeInfo* NativeRegistry::FindStruct(const std::string& name) const {
    for (const auto& x : structs) if (x.name == name) return &x;
    return nullptr;
}
const StructTypeInfo* NativeRegistry::FindStructByKey(const void* key) const {
    for (const auto& x : structs) if (x.cppKey == key && key) return &x;
    return nullptr;
}
const EnumTypeInfo* NativeRegistry::FindEnum(const std::string& name) const {
    for (const auto& x : enums) if (x.name == name) return &x;
    return nullptr;
}
const EnumTypeInfo* NativeRegistry::FindEnumByKey(const void* key) const {
    for (const auto& x : enums) if (x.cppKey == key && key) return &x;
    return nullptr;
}
std::vector<const HandleTypeInfo*> NativeRegistry::FamilyMembers(const std::string& family) const {
    std::vector<const HandleTypeInfo*> out;
    for (const auto& h : handles) if (h.family == family && h.member.empty()) out.push_back(&h);
    for (const auto& h : handles) if (h.family == family && !h.member.empty()) out.push_back(&h);
    return out;
}

// ---------------------------------------------------------------------------
// Callback signatures and native declarations
// ---------------------------------------------------------------------------
namespace {
std::string Trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}
// Splits at top-level occurrences of `sep` (outside <>, () and []).
std::vector<std::string> SplitTop(const std::string& s, char sep) {
    std::vector<std::string> out;
    int depth = 0;
    std::string cur;
    for (char c : s) {
        if (c == '<' || c == '(' || c == '[') ++depth;
        else if (c == '>' || c == ')' || c == ']') --depth;
        if (c == sep && depth == 0) { out.push_back(Trim(cur)); cur.clear(); continue; }
        cur += c;
    }
    if (!Trim(cur).empty() || !out.empty()) out.push_back(Trim(cur));
    return out;
}
}  // namespace

CallbackSig CallbackSig::Parse(const std::string& text) {
    CallbackSig sig;
    const size_t open = text.find('(');
    const size_t close = text.rfind(')');
    if (open == std::string::npos || close == std::string::npos || close < open) { sig.ret = Trim(text); return sig; }
    sig.ret = Trim(text.substr(0, open));
    if (sig.ret.empty()) sig.ret = "void";
    for (const std::string& p : SplitTop(text.substr(open + 1, close - open - 1), ',')) if (!p.empty()) sig.params.push_back(p);
    return sig;
}
std::string CallbackSig::Text() const {
    std::string s = ret + "(";
    for (size_t i = 0; i < params.size(); ++i) { if (i) s += ","; s += params[i]; }
    return s + ")";
}
bool ParseCallbackTypeName(const std::string& typeName, std::vector<CallbackSig>& out) {
    out.clear();
    if (typeName.size() < 10 || typeName.compare(0, 9, "callback<") != 0 || typeName.back() != '>') return false;
    for (const std::string& part : SplitTop(typeName.substr(9, typeName.size() - 10), '|')) out.push_back(CallbackSig::Parse(part));
    return !out.empty();
}

NativeDecl& NativeDecl::Params(const std::string& list) {
    paramNames.clear();
    paramDefaults.clear();
    for (const std::string& item : SplitTop(list, ',')) {
        if (item.empty()) continue;
        const size_t eq = item.find('=');
        paramNames.push_back(Trim(eq == std::string::npos ? item : item.substr(0, eq)));
        paramDefaults.push_back(eq == std::string::npos ? std::string() : Trim(item.substr(eq + 1)));
    }
    return *this;
}
NativeDecl& NativeDecl::Callback(size_t index, const std::vector<std::string>& signatures) {
    if (callbacks.size() <= index) callbacks.resize(index + 1);
    callbacks[index].clear();
    for (const auto& t : signatures) callbacks[index].push_back(CallbackSig::Parse(t));
    return *this;
}

// ---------------------------------------------------------------------------
// CompileResult
// ---------------------------------------------------------------------------
bool CompileResult::HasErrors() const {
    for (const auto& d : diagnostics) if (d.severity == Severity::Error) return true;
    return false;
}
std::string CompileResult::FormatDiagnostics() const {
    std::string out;
    for (const auto& d : diagnostics) { out += FormatDiagnostic(d); out += "\n"; }
    return out;
}

// ---------------------------------------------------------------------------
// MigrationRegistry
// ---------------------------------------------------------------------------
void MigrationRegistry::Add(MigrationStep step) { steps_.push_back(std::move(step)); }

bool MigrationRegistry::Plan(uint32_t from, uint32_t to, std::vector<const MigrationStep*>& chain, std::string& error) const {
    chain.clear();
    if (from == to) return true;
    if (from > to) {
        error = "snapshot scriptStateVersion " + std::to_string(from) + " is newer than module version " + std::to_string(to);
        return false;
    }
    uint32_t cur = from;
    while (cur < to) {
        const MigrationStep* next = nullptr;
        for (const auto& s : steps_) if (s.fromVersion == cur) { next = &s; break; }
        if (!next) {
            error = "no migration registered from scriptStateVersion " + std::to_string(cur) + " (needed to reach " +
                    std::to_string(to) + ")";
            return false;
        }
        if (next->toVersion <= cur || next->toVersion > to) {
            error = "migration '" + next->name + "' has an invalid target version " + std::to_string(next->toVersion);
            return false;
        }
        chain.push_back(next);
        cur = next->toVersion;
    }
    return true;
}

}  // namespace rscript
