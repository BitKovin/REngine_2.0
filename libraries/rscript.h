// rscript.h - Gameplay scripting language ("rscript"): single public header.
//
// Integration: add rscript.h and the src/rscript_*.cpp files (or the single
// src/rscript_all.cpp unity file) to your project. No CMake target, no linking
// step and no third-party dependency is required. Only standard C++20 is used:
// no compiler intrinsics, no extensions, no platform headers, no exceptions or
// RTTI in the library itself.
//
// Everything below "RSCRIPT_INTERNAL" is implementation detail shared between the
// rscript_*.cpp files; it is invisible to host code unless RSCRIPT_INTERNAL is
// defined before including this header.
#ifndef RSCRIPT_H_INCLUDED
#define RSCRIPT_H_INCLUDED

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <optional>
#include <tuple>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#define RSCRIPT_VERSION_MAJOR 0
#define RSCRIPT_VERSION_MINOR 1
#define RSCRIPT_VERSION_PATCH 0

static_assert(std::numeric_limits<float>::is_iec559 && std::numeric_limits<double>::is_iec559,
              "rscript requires IEEE-754 float and double");
static_assert(sizeof(float) == 4 && sizeof(double) == 8, "rscript requires 32-bit float and 64-bit double");

namespace rscript {

// ---------------------------------------------------------------------------
// Versions of independently-versioned formats (spec section 17.1).
// ---------------------------------------------------------------------------
constexpr uint32_t kBytecodeFormatVersion = 12;   // .smod layout + instruction set
constexpr uint32_t kSnapshotFormatVersion = 3;   // script snapshot layout
constexpr uint32_t kLanguageVersion = 1;

// ---------------------------------------------------------------------------
// Diagnostics
// ---------------------------------------------------------------------------
enum class Severity : uint8_t { Note, Warning, Error };

// Stable diagnostic codes. The numeric value is part of the public contract.
#define RSCRIPT_DIAG_CODES(X)                                                             \
    /* preprocessor 1xxx */                                                               \
    X(IncludeNotFound, 1001)  X(IncludeCycle, 1002)       X(IncludeDepthExceeded, 1003)   \
    X(UnterminatedConditional, 1004) X(UnmatchedDirective, 1005) X(InvalidDirective, 1006)\
    X(MacroRedefinition, 1007) X(MacroArgumentCount, 1008) X(MacroExpansionDepth, 1009)  \
    X(MacroTokenLimit, 1010)  X(PreprocessorExpression, 1011) X(UserError, 1012)          \
    X(UserWarning, 1013)      X(UnknownPragma, 1014)      X(UnterminatedMacroCall, 1015)  \
    /* lexer 2xxx */                                                                      \
    X(InvalidCharacter, 2001) X(UnterminatedString, 2002) X(UnterminatedComment, 2003)    \
    X(InvalidEscape, 2004)    X(InvalidNumber, 2005)      X(LiteralOverflow, 2006)        \
    X(InvalidUtf8, 2007)      X(AmbiguousOctal, 2008)                                     \
    /* parser 3xxx */                                                                     \
    X(SyntaxError, 3001)      X(UnexpectedToken, 3002)    X(InvalidModifierPlacement, 3003)\
    X(UnknownAttribute, 3004) X(NotYetSupported, 3005)    X(InvalidDeclaration, 3006)     \
    /* semantic analysis 4xxx */                                                          \
    X(UnknownSymbol, 4001)    X(UnknownType, 4002)        X(Redefinition, 4003)           \
    X(TypeMismatch, 4004)     X(InvalidOverload, 4005)    X(AmbiguousOverload, 4006)      \
    X(InvalidOperands, 4007)  X(ArgumentCount, 4008)      X(MissingReturn, 4009)          \
    X(ReturnMismatch, 4010)   X(BreakOutsideLoop, 4011)   X(ContinueOutsideLoop, 4012)    \
    X(AssignToConst, 4013)    X(NotAssignable, 4014)      X(ConstantRequired, 4015)       \
    X(ConstantOutOfRange, 4016) X(InvalidCast, 4017)      X(AwaitOutsideCoroutine, 4018)  \
    X(AwaitPosition, 4019)    X(SpawnTarget, 4020)        X(CoroutineCallContext, 4021)   \
    X(InvalidDefer, 4022)     X(MissingInitializer, 4023) X(DuplicateCase, 4024)          \
    X(SwitchFallthrough, 4025) X(NonExhaustiveSwitch, 4026) X(EnumConversion, 4027)       \
    X(ExternGlobalMismatch, 4028) X(NativeTypeUnknown, 4029) X(DuplicateCheckpoint, 4030) \
    X(InvalidGlobal, 4031)    X(UnreachableCode, 4032)  X(IndexOutOfRange, 4033)  X(UseBeforeAssign, 4034)                                   \
    /* effects, safety, persistence 5xxx */                                               \
    X(PureViolation, 5001)    X(WorkerUnsafe, 5002)       X(NonPersistableLive, 5003)     \
    X(NonPersistableGlobal, 5004) X(DuplicateStableId, 5005)                              \
    /* code generation, module loading 6xxx */                                            \
    X(CodegenLimit, 6001)     X(VerifyFailed, 6002)       X(ModuleFormat, 6101)           \
    X(ModuleVersion, 6102)    X(NativeBindingMissing, 6103) X(NativeSignatureMismatch, 6104)

enum class DiagCode : uint16_t {
    None = 0,
#define RSCRIPT_X(name, value) name = value,
    RSCRIPT_DIAG_CODES(RSCRIPT_X)
#undef RSCRIPT_X
};

const char* DiagCodeName(DiagCode code);       // "IncludeNotFound"
std::string DiagCodeString(DiagCode code);     // "RS1001"

struct Diagnostic {
    Severity severity = Severity::Error;
    DiagCode code = DiagCode::None;
    std::string message;
    std::string file;
    uint32_t line = 0;                 // 1-based
    uint32_t column = 0;               // 1-based, counted in bytes (documented unit)
    std::vector<std::string> notes;
    std::vector<std::string> trace;    // include / macro expansion trace, innermost first
};
std::string FormatDiagnostic(const Diagnostic& d);

// ---------------------------------------------------------------------------
// Source loading (host supplied; the library never touches the file system)
// ---------------------------------------------------------------------------
struct SourceFile {
    std::string path;   // canonical identity chosen by the host (VFS path, asset id, ...)
    std::string text;   // UTF-8
};

struct IncludeRequest {
    std::string name;            // text between the quotes / angle brackets
    bool angled = false;         // <name> versus "name"
    std::string includingPath;   // canonical identity of the including file
};

class IIncludeResolver {
public:
    virtual ~IIncludeResolver() = default;
    // Return true and fill `out` on success. On failure append every location that
    // was tried to `attempted` (used in the diagnostic).
    virtual bool Resolve(const IncludeRequest& request, SourceFile& out, std::vector<std::string>& attempted) = 0;
};

// Pure in-memory resolver: useful for tests, tools and archive-backed hosts that
// pre-load their sources. Quoted includes resolve relative to the including file
// first and then through `includePaths`; angled includes through `libraryRoots`.
class MemoryIncludeResolver : public IIncludeResolver {
public:
    void Add(const std::string& path, const std::string& text);
    std::vector<std::string> includePaths;
    std::vector<std::string> libraryRoots;
    bool Resolve(const IncludeRequest& request, SourceFile& out, std::vector<std::string>& attempted) override;
private:
    std::map<std::string, std::string> files_;
};

std::string NormalizePath(const std::string& path);                    // '/' separators, resolves . and ..
std::string DirectoryOf(const std::string& path);
std::string JoinPath(const std::string& dir, const std::string& rel);

struct Dependency {
    std::string path;
    uint64_t hash = 0;     // content hash (FNV-1a 64) for compilation-cache keys
};

uint64_t HashBytes(const void* data, size_t size, uint64_t seed = 0xcbf29ce484222325ull);
uint64_t HashString(std::string_view s);

// ---------------------------------------------------------------------------
// Runtime values and type ids
// ---------------------------------------------------------------------------
using TypeId = uint32_t;
namespace tid {
// Order of I8..F64 matters: (id - I8) is the numeric kind index used by opcodes.
constexpr TypeId Void = 0, Bool = 1, I8 = 2, I16 = 3, I32 = 4, I64 = 5, U8 = 6, U16 = 7, U32 = 8, U64 = 9,
                 F32 = 10, F64 = 11, String = 12, IntLit = 13, FloatLit = 14, Error = 15, VariantLit = 16, FirstDynamic = 17;
}  // namespace tid

// One virtual-machine register. All scalar values are normalised into 64 bits:
// signed integers sign-extended, unsigned zero-extended, floats in the low bits.
// Accessors use memcpy so no union type-punning is involved (portable C++).
struct Slot {
    uint64_t bits = 0;
    static Slot FromI(int64_t v) { Slot s; s.bits = static_cast<uint64_t>(v); return s; }
    static Slot FromU(uint64_t v) { Slot s; s.bits = v; return s; }
    static Slot FromB(bool v) { Slot s; s.bits = v ? 1u : 0u; return s; }
    static Slot FromF32(float v) { Slot s; uint32_t t; std::memcpy(&t, &v, 4); s.bits = t; return s; }
    static Slot FromF64(double v) { Slot s; std::memcpy(&s.bits, &v, 8); return s; }
    int64_t I() const { return static_cast<int64_t>(bits); }
    uint64_t U() const { return bits; }
    bool B() const { return bits != 0; }
    float F32() const { uint32_t t = static_cast<uint32_t>(bits); float v; std::memcpy(&v, &t, 4); return v; }
    double F64() const { double v; std::memcpy(&v, &bits, 8); return v; }
};

// Host-side tagged value used by the host API (calls, globals, asset overrides, native async requests and results).
// A struct, tuple or Option is a Kind::Struct whose `items` are the fields in declaration order (Option<T>: [has, value];
// `None()` may omit the value; a tuple: the elements).
struct ScriptValue {
    enum class Kind : uint8_t { None, Bool, Int, UInt, Float, Double, String, Handle, Struct };
    Kind kind = Kind::None;
    int64_t i = 0;
    uint64_t u = 0;
    double d = 0;
    std::string s;
    std::vector<ScriptValue> items;      // Kind::Struct

    static ScriptValue Bool(bool v) { ScriptValue x; x.kind = Kind::Bool; x.u = v ? 1 : 0; return x; }
    static ScriptValue Int(int64_t v) { ScriptValue x; x.kind = Kind::Int; x.i = v; return x; }
    static ScriptValue UInt(uint64_t v) { ScriptValue x; x.kind = Kind::UInt; x.u = v; return x; }
    static ScriptValue Float(float v) { ScriptValue x; x.kind = Kind::Float; x.d = v; return x; }
    static ScriptValue Double(double v) { ScriptValue x; x.kind = Kind::Double; x.d = v; return x; }
    static ScriptValue String(std::string v) { ScriptValue x; x.kind = Kind::String; x.s = std::move(v); return x; }
    static ScriptValue Handle(uint64_t raw) { ScriptValue x; x.kind = Kind::Handle; x.u = raw; return x; }
    static ScriptValue Null() { return Handle(0); }     // the empty handle (script `null`)
    static ScriptValue Struct(std::vector<ScriptValue> fields) { ScriptValue x; x.kind = Kind::Struct; x.items = std::move(fields); return x; }
    static ScriptValue Tuple(std::vector<ScriptValue> elements) { return Struct(std::move(elements)); }
    static ScriptValue Some(ScriptValue v) { std::vector<ScriptValue> f; f.push_back(Bool(true)); f.push_back(std::move(v)); return Struct(std::move(f)); }
    static ScriptValue None() { std::vector<ScriptValue> f; f.push_back(Bool(false)); return Struct(std::move(f)); }

    template <class T> T As() const;     // converts when lossless, otherwise returns T{}
    bool IsNone() const { return kind == Kind::None; }
    bool IsStruct() const { return kind == Kind::Struct; }
    // Option helpers: HasValue() is true for a Struct whose first item is true.
    bool HasValue() const { return kind == Kind::Struct && !items.empty() && items[0].u != 0; }
    const ScriptValue& Item(size_t k) const { static const ScriptValue none; return k < items.size() ? items[k] : none; }
};

namespace detail {
template <class T> struct StructReg;                                       // registered host struct layouts (see Engine::RegisterStruct)
template <class T> T ValueAsStruct(const ScriptValue& v);
template <class T> ScriptValue StructToValueImpl(const T& v);
template <class T> constexpr bool IsStdOptionalV = false;
template <class T> constexpr bool IsStdOptionalV<std::optional<T>> = true;
}  // namespace detail

template <class T> T ScriptValue::As() const {
    if constexpr (std::is_same_v<T, bool>) {
        return (kind == Kind::Bool || kind == Kind::Int || kind == Kind::UInt) ? (u != 0 || i != 0) : false;
    } else if constexpr (std::is_enum_v<T>) {
        using U = std::underlying_type_t<T>;
        return static_cast<T>(As<U>());
    } else if constexpr (std::is_integral_v<T> && std::is_signed_v<T>) {
        return kind == Kind::Int ? static_cast<T>(i) : (kind == Kind::UInt ? static_cast<T>(u) : T{});
    } else if constexpr (std::is_integral_v<T>) {
        return kind == Kind::UInt ? static_cast<T>(u) : (kind == Kind::Int ? static_cast<T>(i) : T{});
    } else if constexpr (std::is_same_v<T, float>) {
        return (kind == Kind::Float || kind == Kind::Double) ? static_cast<float>(d) : 0.0f;
    } else if constexpr (std::is_same_v<T, double>) {
        return (kind == Kind::Float || kind == Kind::Double) ? d : 0.0;
    } else if constexpr (std::is_same_v<T, std::string>) {
        return kind == Kind::String ? s : std::string();
    } else if constexpr (detail::IsStdOptionalV<T>) {
        if (!HasValue()) return T();
        return T(Item(1).template As<typename T::value_type>());
    } else {
        // a registered host struct (Engine::RegisterStruct) or a handle type (an 8-byte trivially copyable type, kind Handle)
        return detail::ValueAsStruct<T>(*this);
    }
}

inline ScriptValue ToValue(bool v) { return ScriptValue::Bool(v); }
inline ScriptValue ToValue(float v) { return ScriptValue::Float(v); }
inline ScriptValue ToValue(double v) { return ScriptValue::Double(v); }
inline ScriptValue ToValue(const char* v) { return ScriptValue::String(v ? v : ""); }
inline ScriptValue ToValue(const std::string& v) { return ScriptValue::String(v); }
inline ScriptValue ToValue(std::string_view v) { return ScriptValue::String(std::string(v)); }
inline ScriptValue ToValue(const ScriptValue& v) { return v; }
template <class T, std::enable_if_t<std::is_integral_v<T> && !std::is_same_v<T, bool>, int> = 0>
ScriptValue ToValue(T v) {
    if constexpr (std::is_signed_v<T>) return ScriptValue::Int(static_cast<int64_t>(v));
    else return ScriptValue::UInt(static_cast<uint64_t>(v));
}
// A native enum (Engine::RegisterEnum) travels as its number; the script side converts it (or an enumerator name given as a string).
template <class T, std::enable_if_t<std::is_enum_v<T>, int> = 0>
ScriptValue ToValue(T v) { return ToValue(static_cast<std::underlying_type_t<T>>(v)); }
template <class T> ScriptValue ToValue(const std::optional<T>& v);
// A registered host struct or handle type (Engine::RegisterStruct / RegisterHandleType): one overload for every other class type.
template <class T, std::enable_if_t<std::is_class_v<T> && !std::is_same_v<T, std::string> && !std::is_same_v<T, std::string_view> &&
                                    !std::is_same_v<T, ScriptValue> && !detail::IsStdOptionalV<T>, int> = 0>
ScriptValue ToValue(const T& v) { return detail::StructToValueImpl<T>(v); }
template <class T> ScriptValue ToValue(const std::optional<T>& v) { return v ? ScriptValue::Some(ToValue(*v)) : ScriptValue::None(); }

// ---------------------------------------------------------------------------
// Faults and execution results
// ---------------------------------------------------------------------------
enum class FaultKind : uint8_t {
    None, IntegerOverflow, DivideByZero, InvalidShift, InvalidConversion, StackOverflow, CallDepth,
    BudgetExceeded, OutOfMemory, NativeError, AwaitedTaskFaulted, AwaitedTaskCancelled, TaskReleased,
    InvalidArgument, Trap, InvalidBytecode, InvalidState, MissingNative, TaskLimit, IndexOutOfRange, KeyNotFound
};
const char* FaultKindName(FaultKind k);

struct Fault {
    FaultKind kind = FaultKind::None;
    std::string message;
    std::string function;
    std::string file;
    uint32_t line = 0, column = 0;
    std::vector<std::string> callStack;   // innermost first, "Function (file:line)"
    uint64_t taskId = 0;                  // 0 for synchronous calls
};
std::string FormatFault(const Fault& f);

enum class ExecStatus : uint8_t { Completed, Suspended, Faulted, Cancelled };

struct CallResult {
    ExecStatus status = ExecStatus::Completed;
    ScriptValue value;
    Fault fault;
    std::string error;       // host-API misuse (unknown function, bad arguments)
    bool Ok() const { return status == ExecStatus::Completed && error.empty(); }
    template <class T> T Get() const { return value.As<T>(); }
};

using TaskId = uint64_t;
enum class TaskState : uint8_t {
    Queued, Running, WaitingTimer, WaitingFrames, WaitingTask, Ready, Completed, Faulted, Cancelled,
    WaitingNative   // a native async operation (spec 13.4): a task without script code, completed by the host
};
const char* TaskStateName(TaskState s);

struct TaskInfo {
    TaskId id = 0;
    TaskId parent = 0;     // 0 = instance root group
    std::string function;  // stable function id
    TaskState state = TaskState::Queued;
    std::string waitDescription;
    std::string continuation;   // current continuation id (waiting tasks)
    bool hasResult = false;
    ScriptValue result;
    Fault fault;
};

// ---------------------------------------------------------------------------
// Bytecode
// ---------------------------------------------------------------------------
// Numeric kind index: (typeId - tid::I8): I8,I16,I32,I64,U8,U16,U32,U64,F32,F64.
#define RSCRIPT_FAMILY(NAME) NAME##_I8, NAME##_I16, NAME##_I32, NAME##_I64, NAME##_U8, NAME##_U16, \
                             NAME##_U32, NAME##_U64, NAME##_F32, NAME##_F64,

enum class Op : uint16_t {
    Nop, Mov, LoadK, LoadI, LoadStr, LoadG, StoreG, LoadX, StoreX, Jmp, JmpF, JmpT,
    Cvt,                                       // a=dst b=src imm=(srcTypeId<<8 | dstTypeId)
    RSCRIPT_FAMILY(Add) RSCRIPT_FAMILY(Sub) RSCRIPT_FAMILY(Mul) RSCRIPT_FAMILY(Div)
    RSCRIPT_FAMILY(Mod) RSCRIPT_FAMILY(Neg) RSCRIPT_FAMILY(BNot) RSCRIPT_FAMILY(Shl) RSCRIPT_FAMILY(Shr)
    RSCRIPT_FAMILY(Eq) RSCRIPT_FAMILY(Ne) RSCRIPT_FAMILY(Lt) RSCRIPT_FAMILY(Le)
    RSCRIPT_FAMILY(AddK)                       // a=dst b=src imm=int32 constant (checked add)
    RSCRIPT_FAMILY(JEq) RSCRIPT_FAMILY(JNe)    // fused compare-and-branch: a,b operands, imm=target;
    RSCRIPT_FAMILY(JLt) RSCRIPT_FAMILY(JLe)    //   jump when the comparison is true
    RSCRIPT_FAMILY(JNLt) RSCRIPT_FAMILY(JNLe)  //   jump when the comparison is NOT true (NaN-correct)
    RSCRIPT_FAMILY(IncJLt)                     // counted loop: a += 1 (checked); jump to imm if a < b
    // constant-operand forms (int kinds only for the families): a=dst b=src imm=int32 constant
    RSCRIPT_FAMILY(MulK)                       // checked multiply
    RSCRIPT_FAMILY(DivK) RSCRIPT_FAMILY(ModK)  // imm must be >= 1 (so neither faults); enforced by the verifier
    BAndK, BOrK, BXorK,                        // imm sign-extended to 64 bits
    FAddK, FSubK, FMulK, FDivK,                // float32: imm = the constant's float32 bits
    // compare a register with a constant and branch: a=register, constant = b | (c << 16) (int32), imm=target
    JEqK, JNeK,                                // bit equality (every int kind, bool, enum)
    JLtKS, JLeKS, JGtKS, JGeKS,                // signed ints
    JLtKU, JLeKU, JGtKU, JGeKU,                // unsigned ints (constant >= 0)
    FJLtK, FJLeK, FJGtK, FJGeK,                // float32: jump when the comparison is true
    FJNLtK, FJNLeK, FJNGtK, FJNGeK,            // float32: jump when it is NOT true (NaN-correct)
    BAnd, BOr, BXor, Not, Concat, EqStr, NeStr,
    Call,        // a=argBase imm=function index (callee frame overlaps caller registers, result in a)
    CallN,       // a=argBase imm=native index
    Ret,         // a=value register
    RetN,        // a=first value register, b=slot count (struct return)
    RetV,
    IdxMul,      // a=dst b=index register c=stride imm=count: a = b*c, faults when b is not in [0,count)
    LdIdx,       // a=dst b=base register c=offset register imm=k: a = R[b + R[c] + k]
    StIdx,       // a=src b=base register c=offset register imm=k: R[b + R[c] + k] = a
    LdGIdx,      // a=dst c=offset register imm=slot: a = G[imm + R[c]]
    StGIdx,      // a=src c=offset register imm=slot: G[imm + R[c]] = a
    // dynamic arrays (a value is a heap handle in one slot; handle 0 is the empty array)
    ArrOff,      // a=dst b=array c=index register imm=stride: a = index*stride, faults unless index < length
    ArrLd,       // a=dst b=array c=offset register imm=k: a = data[R[c] + k]
    ArrSt,       // a=src b=array c=offset register imm=k: data[R[c] + k] = a
    ArrLen,      // a=dst b=array
    ArrCopy,     // a=dst b=array: independent copy (value semantics)
    ArrAdd,      // a=array(in/out) b=first value register imm=stride | element type << 16 | kArrNoStrings (see detail::kArrStrideMask)
    ArrRemove,   // a=array b=index register imm=stride
    ArrClear,    // a=array
    ArrResize,   // a=array(in/out) b=length register imm as ArrAdd
    ArrReserve,  // a=array(in/out) b=capacity register imm as ArrAdd
    ArrGet,      // a=dst b=array c=index register: single-slot element read, bounds-checked (fast path)
    ArrPut,      // a=src b=array c=index register: single-slot element write, bounds-checked (fast path)
    ArrLdF,      // a=dst b=array c=index register imm=(stride<<16)|field: a = element[c].field, one handle decode, bounds-checked
    ArrStF,      // a=src b=array c=index register imm=(stride<<16)|field: element[c].field = a
    ArrLdN,      // a=first dst b=array c=index register imm=stride: a..a+stride-1 = element[c] (whole element)
    ArrStN,      // a=first src b=array c=index register imm=stride: element[c] = a..a+stride-1
    // Span<T> / ReadOnlySpan<T>: a value of three slots (array handle, first element, length) that views a dynamic array
    SpanIdx,     // a=dst b=span (3 slots) c=index register: a = first + index (the element index in the array), faults unless index < length
    SpanFill,    // a=span (3 slots) b=value register (imm slots): every element of the span = the value
    SpanCopy,    // a=source span (3 slots) b=destination span (3 slots) imm=element slots: copies the source into the destination (overlap-safe)
    SpanSlice,   // a=dst span (3 slots) b=source span (3 slots) c=start register (length is in c+1): a = b[start, start + length)
    // lane-fused ops (optimizer output): n identical scalar ops on consecutive registers, executed lane by lane in order
    VAdd,        // a b c imm=n: R[a+i] = R[b+i] + R[c+i] (float32)
    VSub,
    VMul,
    VDiv,
    VAddK,       // a b c=n imm=float32 bits: R[a+i] = R[b+i] + K
    VSubK,
    VMulK,
    VDivK,
    MovN,        // a b c=n: R[a+i] = R[b+i]
    ConcatN,     // a=dst b=first operand register c=count (>= 2): a = R[b] + R[b+1] + ... as one string (interned once)
    // fixed-size array element with a run-time index, single-slot elements: bounds check and access in one op
    LdGA,        // a=dst b=element count c=index register imm=slot: a = G[imm + R[c]], faults unless R[c] < b
    StGA,        // a=src b=element count c=index register imm=slot: G[imm + R[c]] = a
    LdRA,        // a=dst b=base register c=index register imm=(k<<16)|count: a = R[b + k + R[c]], faults unless R[c] < count
    StRA,        // a=src b=base register c=index register imm=(k<<16)|count: R[b + k + R[c]] = a
    ArrFree,     // a=array: release the buffer now (scope exit / overwrite); the register becomes the empty array
    Spawn,       // a=dst(task id) b=argBase c=1: nobody keeps the handle (dropped when finished) imm=function index
    StartNative, // a=dst(task id of the operation) b=argBase c=1: detached imm=native index (an async native: starts the operation)
    AwaitTime,   // b=seconds register, c=resume point index
    AwaitFrames, // b=frame-count register, c=resume point index
    AwaitTask,   // a=dst b=task register c=resume point index
    AwaitCall,   // a=dst b=argBase c=resume point index imm=function index (spawn + await)
    AwaitAny,    // a=dst(index of the first finished task, source order) b=first task register (n consecutive) c=resume point index imm=n
    CancelAll,   // a=first task register b=n c=register holding the index to keep: cancels every other task of the group
    DeferPush,   // imm=cleanup index
    DeferRun,    // run (and pop) the innermost cleanup of this frame
    DeferEnd,    // end of a cleanup block
    Trap,        // imm=string constant index (message)
    // appended after Trap so that the numbering of every older opcode (and thus saved modules) is unchanged
    ArrAlgo,     // a=array(in/out) b=first argument register c=sub-operation | element kind << 8 imm as ArrAdd: see detail::ArrAlgoOp
    OpCount
};
#undef RSCRIPT_FAMILY

constexpr uint32_t kNumericKinds = 10;
inline Op NumericOp(Op familyBase, TypeId numericType) {
    return static_cast<Op>(static_cast<uint16_t>(familyBase) + static_cast<uint16_t>(numericType - tid::I8));
}
const char* OpName(Op op);

struct Instr {
    uint16_t op = 0;
    uint16_t a = 0, b = 0, c = 0;
    int32_t imm = 0;
};

// ---------------------------------------------------------------------------
// Types and module (immutable compiled code + metadata)
// ---------------------------------------------------------------------------
enum class TypeKind : uint8_t { Void, Bool, Int, UInt, Float, String, Enum, Handle, Task, Struct, IntLit, FloatLit, Error, Array, DynArray, VariantLit,
                                Callback   // the type of a native's callback parameter (a script function chosen at compile time; never a value of the language)
};

struct EnumValue { std::string name; int64_t value = 0; };

// A struct field. Struct values are flattened into consecutive 8-byte slots: `slot` is the field's first slot
// inside the struct, nested structs occupy `TypeDesc::slots` consecutive slots.
struct StructField { std::string name; TypeId type = 0; uint32_t slot = 0; };

// One scalar leaf of a (possibly nested) struct value.
struct StructLeaf { std::string path; TypeId type = 0; uint32_t slot = 0; };

// Stable identity of a leaf: "cfg" + "pos.x" -> "cfg.pos.x"; "hits" + "[2]" -> "hits[2]".
inline std::string LeafId(const std::string& base, const std::string& path) {
    if (path.empty()) return base;
    return path[0] == '[' ? base + path : base + "." + path;
}

struct TypeDesc {
    TypeKind kind = TypeKind::Error;
    uint8_t bits = 0;                 // numeric width
    std::string name;                 // canonical script spelling, e.g. "int32", "Task<void>"
    TypeId elem = 0;                  // Task<T> / Array element type
    uint32_t count = 0;               // Array: number of elements (fixed-size arrays only)
    TypeId underlying = 0;            // enum
    bool flags = false;               // flags enum
    bool persistable = false;         // Handle types: a persistence adapter is registered
    bool sendable = false;            // Handle types: registered worker-safe
    TypeId base = tid::Error;         // Handle types: the static base type of a handle family member (tid::Error = none); implicit upcast only
    std::vector<EnumValue> enumerators;
    std::vector<StructField> fields;  // Struct
    uint32_t slots = 1;               // number of 8-byte slots a value occupies (structs: sum of field slots)
};

struct TypeTable {
    std::vector<TypeDesc> types;
    TypeTable();                                       // builtin types at fixed ids
    TypeId Find(const std::string& canonicalName) const;   // tid::Error when absent
    TypeId AddHandle(const std::string& name);
    TypeId AddCallback();                              // the shared "$callback" type of native callback parameters
    bool IsHandleBase(TypeId base, TypeId derived) const;   // `derived` is `base` or has it in its static base chain (both handle types)
    TypeId HandleRoot(TypeId t) const;                 // the root of a handle's base chain
    TypeId AddEnum(const std::string& name, TypeId underlying, bool flags, std::vector<EnumValue> values);
    TypeId TaskOf(TypeId elem);                        // interned
    TypeId AddStruct(const std::string& name, std::vector<StructField> fields);   // computes slots/offsets
    TypeId DynArrayOf(TypeId elem);                    // interned dynamic array "T[]" (one slot: a heap handle)
    TypeId ArrayOf(TypeId elem, uint32_t count);       // interned fixed-size array "T[N]"; slots = N * slots(T)
    TypeId MapOf(TypeId key, TypeId value);            // interned "Map<K, V>": a dynamic array (kind DynArray) of the struct "Map<K, V>.Entry { key, value }" sorted by key
    bool IsMap(TypeId t) const { const TypeDesc& d = Get(t); return d.kind == TypeKind::DynArray && d.name.compare(0, 4, "Map<") == 0; }
    TypeId MapKey(TypeId t) const { return Get(Get(t).elem).fields[0].type; }       // t must be a map
    TypeId MapValue(TypeId t) const { return Get(Get(t).elem).fields[1].type; }
    bool IsAggregate(TypeId t) const { TypeKind k = Get(t).kind; return k == TypeKind::Struct || k == TypeKind::Array; }
    uint32_t Slots(TypeId t) const { return Get(t).slots; }
    bool IsStruct(TypeId t) const { return Get(t).kind == TypeKind::Struct; }
    bool IsSpan(TypeId t) const;                       // Span<T> / ReadOnlySpan<T>: a synthesised struct { handle, first, length }
    void Leaves(TypeId t, std::vector<StructLeaf>& out, const std::string& prefix = std::string(), uint32_t base = 0) const;
    bool IsEqualityComparable(TypeId t) const;
    const TypeDesc& Get(TypeId id) const { return types[id < types.size() ? id : tid::Error]; }
    bool IsInteger(TypeId t) const { TypeKind k = Get(t).kind; return k == TypeKind::Int || k == TypeKind::UInt; }
    bool IsNumeric(TypeId t) const { TypeKind k = Get(t).kind; return k == TypeKind::Int || k == TypeKind::UInt || k == TypeKind::Float; }
    bool IsSigned(TypeId t) const { return Get(t).kind == TypeKind::Int; }
    bool IsPersistable(TypeId t) const;                // spec 5.11 (milestone-1 type set)
    bool IsSendable(TypeId t) const;                   // spec 5.10
    const std::string& Name(TypeId t) const { return Get(t).name; }
};

enum FnFlags : uint32_t {
    kFnPure = 1, kFnDeterministic = 2, kFnCoroutine = 4, kFnAsync = 8, kFnSafe = 16, kFnSuspend = 32,
    kFnInternal = 64   // compiler-synthesised (global initialiser)
};

enum class WaitKind : uint8_t { None, Timer, Frames, Task, Any };

// A live value stored in a coroutine frame at a suspension point. The id is a
// stable logical identity; `reg` is only a physical location and is never persisted.
struct FrameField { uint16_t reg = 0; TypeId type = 0; std::string id; };

struct ResumePoint {
    std::string id;            // continuation identity (generated, or explicit checkpoint label)
    bool explicitLabel = false;
    uint32_t pc = 0;           // instruction to continue at (absolute index)
    uint16_t dst = 0;          // register receiving the awaited result
    bool hasDst = false;
    WaitKind wait = WaitKind::None;
    TypeId resultType = tid::Void;
    uint16_t anyBase = 0, anyCount = 0;   // WaitKind::Any: the task handles live in registers [anyBase, anyBase + anyCount)
    std::vector<FrameField> live;
};

struct CleanupInfo { std::string id; uint32_t pc = 0; };

struct FunctionInfo {
    std::string name;
    std::string stableId;                 // qualified name + canonical signature
    std::vector<TypeId> params;           // one entry per scalar leaf (a struct parameter contributes its leaves)
    std::vector<std::string> paramNames;  // parallel to params ("v.x" for a leaf of struct parameter v)
    std::vector<TypeId> declParams;       // one entry per declared parameter (a struct parameter is one entry)
    std::vector<std::string> declParamNames;
    TypeId ret = tid::Void;
    uint32_t flags = 0;
    uint32_t outSlots = 0;                // slots of by-reference parameters returned after the result (see ARCHITECTURE: copy-in/copy-out)
    uint32_t codeStart = 0, codeEnd = 0;  // [start, end) in Module::code
    void (*nativeBody)() = nullptr;       // Native AOT: the aot::NativeBodyFn that runs this function as C++ (run time only, never serialized)
    bool nativeOnWorkers = false;         // ... also on worker threads: the body never needs the owner thread
    uint32_t numRegs = 0;
    uint32_t fileIndex = 0;
    std::vector<ResumePoint> resumes;
    std::vector<CleanupInfo> cleanups;
    bool IsCoroutine() const { return (flags & kFnCoroutine) != 0; }
};

enum GlobalFlags : uint32_t {
    kGlobalTransient = 1, kGlobalExtern = 2, kGlobalConst = 4, kGlobalExpose = 8, kGlobalReadOnly = 16,
    kGlobalHidden = 32
};

struct GlobalInfo {
    std::string name;
    std::string stableId;
    TypeId type = tid::Error;
    uint32_t flags = 0;
    uint32_t slot = 0;           // index into instance storage, or into Module::externs when extern
    // Editor metadata only (never influences execution, persistence or scheduling).
    std::string category, tooltip;
    bool hasRange = false;
    double rangeMin = 0, rangeMax = 0;
};

struct NativeRef { std::string name; std::string signature; bool async = false; };
struct ExternRef { std::string name; TypeId type = tid::Error; bool writable = false; };

struct StrKeyHash {
    using is_transparent = void;
    size_t operator()(std::string_view s) const { return std::hash<std::string_view>()(s); }
};

namespace detail {
// Text -> index into a list of strings: open addressing over (hash, index) pairs, so a lookup touches the text of a string only when its hash
// matches. Used for the literals of a module and for the strings a script instance creates.
class StrTable {
public:
    static uint32_t Hash(std::string_view s) {   // in memory only, never stored
        constexpr uint64_t k = 0x9E3779B97F4A7C15ull;
        const char* p = s.data();
        size_t n = s.size();
        uint64_t h = (static_cast<uint64_t>(n) + 1) * k;
        auto mix = [&h](uint64_t v) { h = (h ^ v) * k; h ^= h >> 32; };
        auto load = [](const char* q, size_t bytes) { uint64_t v = 0; std::memcpy(&v, q, bytes); return v; };
        if (n >= 8) {
            for (; n > 8; n -= 8, p += 8) mix(load(p, 8));
            mix(load(p + n - 8, 8));            // the last 8 bytes, overlapping what was read
        } else if (n >= 4) {
            mix(load(p, 4) | (load(p + n - 4, 4) << 32));
        } else if (n > 0) {
            mix(static_cast<unsigned char>(p[0]) | (static_cast<uint64_t>(static_cast<unsigned char>(p[n / 2])) << 8) | (static_cast<uint64_t>(static_cast<unsigned char>(p[n - 1])) << 16));
        }
        h *= 0xD6E8FEB86659FD93ull;              // a difference in the last bytes has reached only the upper half so far
        return static_cast<uint32_t>(h ^ (h >> 32));
    }
    // The index of the string with this text, or UINT32_MAX.
    uint32_t Find(std::string_view s, uint32_t hash, const std::vector<std::string>& texts) const {
        if (slots_.empty()) return UINT32_MAX;
        const size_t mask = slots_.size() - 1;
        for (size_t i = hash & mask;; i = (i + 1) & mask) {
            const Entry& e = slots_[i];
            if (e.index1 == 0) return UINT32_MAX;
            if (e.hash == hash && Same(texts[e.index1 - 1], s)) return e.index1 - 1;
        }
    }
    void Insert(uint32_t index, uint32_t hash) {   // not in the table yet
        if ((count_ + 1) * 2 > slots_.size()) Rehash(slots_.empty() ? 64 : slots_.size() * 2);
        Put(Entry{hash, index + 1});
        ++count_;
    }
    size_t Count() const { return count_; }
    // Keeps the entries `alive(index)` is true for.
    template <class F> void Retain(F alive) {
        std::vector<Entry> old;
        old.swap(slots_);
        size_t n = 0;
        for (const Entry& e : old) if (e.index1 != 0 && alive(e.index1 - 1)) ++n;
        size_t size = 64;
        while (size < n * 4) size *= 2;
        slots_.assign(size, Entry());
        for (const Entry& e : old) if (e.index1 != 0 && alive(e.index1 - 1)) Put(e);
        count_ = n;
    }

private:
    static bool Same(const std::string& a, std::string_view b) {   // short texts without a library call
        const size_t n = b.size();
        if (a.size() != n) return false;
        if (n < 8 || n > 16) return std::memcmp(a.data(), b.data(), n) == 0;
        uint64_t x[2], y[2];
        std::memcpy(&x[0], a.data(), 8); std::memcpy(&x[1], a.data() + n - 8, 8);
        std::memcpy(&y[0], b.data(), 8); std::memcpy(&y[1], b.data() + n - 8, 8);
        return x[0] == y[0] && x[1] == y[1];
    }
    struct Entry { uint32_t hash = 0, index1 = 0; };   // index + 1; 0 = empty
    void Put(const Entry& e) {
        const size_t mask = slots_.size() - 1;
        size_t i = e.hash & mask;
        while (slots_[i].index1 != 0) i = (i + 1) & mask;
        slots_[i] = e;
    }
    void Rehash(size_t size) {
        std::vector<Entry> old;
        old.swap(slots_);
        slots_.assign(size, Entry());
        for (const Entry& e : old) if (e.index1 != 0) Put(e);
    }
    std::vector<Entry> slots_;
    size_t count_ = 0;
};

// How a dynamic array stores its elements. Elements whose values all fit in four bytes (bool and 8-bit integers: one) are packed, so a float[] or
// an array of { float x, y; int32 id; } takes the memory it would take in C++. Registers stay 64-bit slots.
struct ArrayLayout {
    uint32_t stride = 0;                  // slots per element; 0 = the type is no array's element type
    uint32_t width = 8;                   // bytes per slot in the buffer: 1, 4 or 8
    std::vector<uint8_t> isSigned;        // per slot of an element: sign-extended when it is read into a register
};
}  // namespace detail

struct Module {
    std::string moduleId;                 // stable asset/module identity
    uint32_t scriptStateVersion = 1;      // from the build manifest (CompileOptions), never from source
    uint64_t sourceHash = 0;              // diagnostic only
    uint64_t registrySignature = 0;       // native registry contract the module was compiled against
    TypeTable types;
    std::vector<FunctionInfo> functions;
    std::vector<GlobalInfo> globals;
    uint32_t numGlobalSlots = 0;
    std::vector<NativeRef> natives;
    std::vector<ExternRef> externs;
    std::vector<std::string> strings;
    std::vector<uint64_t> constants;
    std::vector<Instr> code;
    std::vector<std::string> files;       // debug: file table
    std::vector<uint16_t> dbgFile;        // per instruction
    std::vector<uint32_t> dbgLine;
    std::vector<uint16_t> dbgCol;
    std::vector<Dependency> dependencies;
    int32_t initFunction = -1;            // synthesised global initialiser, or -1

    // Lookups (rebuilt by BuildIndex; call after loading).
    void BuildIndex();
    int32_t FindFunctionById(std::string_view stableId) const;
    std::vector<int32_t> FindFunctionsByName(const std::string& name) const;
    int32_t FindGlobal(const std::string& name) const;
    int32_t FindGlobalById(const std::string& stableId) const;
    std::unordered_map<std::string, int32_t, StrKeyHash, std::equal_to<>> functionById_;
    std::unordered_map<std::string, std::vector<int32_t>, StrKeyHash, std::equal_to<>> functionsByName_;
    std::unordered_map<std::string, int32_t> globalByName_;
    std::unordered_map<std::string, int32_t> globalById_;
    detail::StrTable literals_;           // text -> index into `strings`
    std::vector<detail::ArrayLayout> arrayLayouts_;   // by element TypeId
};

bool SerializeModule(const Module& module, std::vector<uint8_t>& out);
bool DeserializeModule(const uint8_t* data, size_t size, Module& out, std::vector<Diagnostic>& errors);
bool VerifyModule(const Module& module, std::vector<Diagnostic>& errors);
std::string DisassembleModule(const Module& module);

// ---------------------------------------------------------------------------
// Native registration (typed thunks generated from C++ signatures)
// ---------------------------------------------------------------------------
enum class ThreadDomain : uint8_t { Any, Owner, Main, Render, Physics };

enum NativeEffect : uint32_t {
    kFxNone = 0, kFxReadsWorld = 1, kFxWritesWorld = 2, kFxIO = 4, kFxAlloc = 8, kFxEvents = 16
};

struct NativeInfo {
    ThreadDomain domain = ThreadDomain::Owner;   // conservative defaults: not worker-safe, not pure
    uint32_t effects = kFxWritesWorld;
    bool pure = false;                           // no observable effects; implies domain Any
    bool deterministic = false;
    static NativeInfo Pure() { NativeInfo i; i.domain = ThreadDomain::Any; i.effects = kFxNone; i.pure = true; i.deterministic = true; return i; }
    static NativeInfo WorkerSafeRead() { NativeInfo i; i.domain = ThreadDomain::Any; i.effects = kFxReadsWorld; return i; }
    static NativeInfo OwnerWrite() { return NativeInfo(); }
};

class Instance;

// A function resolved once by Instance::Find; calling through it skips name lookup and overload resolution.
struct FunctionHandle {
    int32_t index = -1;
    bool Valid() const { return index >= 0; }
};

// Context handed to natives that declare `NativeCall&` as their first parameter.
class NativeCall {
public:
    Instance* instance = nullptr;
    void* owner = nullptr;                // host owner context passed at instance creation
    bool failed = false;
    bool worker = false;                  // true while running on an IThreadPool worker
    std::string error;
    FaultKind failKind = FaultKind::NativeError;
    void Fail(const std::string& message, FaultKind kind = FaultKind::NativeError) { failed = true; error = message; failKind = kind; }
    std::string_view Str(Slot s) const;   // resolve a script string argument
    Slot MakeStr(std::string_view v);     // intern a string result (faults on budget exhaustion)
    uint32_t MaxStringBytes() const;      // the instance's limit for one string: check before building a big result
    // Dynamic arrays (a native's `std::vector<T>` result / parameter go through these; scalar and string elements, one slot each).
    // MakeArray copies `count` element slots into a new script array (the handle of the empty array for 0); when the elements are
    // strings, intern them first and pass hasStrings = true so the string collector scans the array. Owner thread only.
    Slot MakeArray(const Slot* elems, size_t count, bool hasStrings);
    bool ReadArray(Slot handle, std::vector<Slot>& out) const;   // a copy of the element slots; false for a stale or foreign handle
};

using NativeThunk = bool (*)(void (*fn)(), NativeCall&, const Slot* args, Slot* ret);

// ---- native asynchronous operations (spec 13.4 / 17.6) ----------------------------------------------------------
// A native registered with Engine::RegisterAsync returns its result later: `T r = await Name(args);` or
// `Task<T> t = spawn Name(args);` starts the operation through `start`, and the host reports completion with
// Instance::CompleteNativeOp / FailNativeOp from the owner thread (an event, never polled). The operation is an
// ordinary child task of the script task that started it, so cancellation, `sync` / `race` / `rush` and ownership apply.
enum class AsyncSavePolicy : uint8_t {
    RejectSave,          // default: a save is refused while the operation is pending
    WaitForCompletion,   // a save waits (SaveTicket) until the host reports completion
    RestartOnLoad,       // the logical request (the arguments) is saved and `start` is called again on restore; must be idempotent
    SnapshotAndRestore,  // `capture` serializes the host's logical request; `restore` reconnects the operation on restore
    CancelOnSave         // the save cancels the pending operation (`cancel` is called) and stores the cancellation: the awaiting task
                         // sees "awaited task was cancelled" when it resumes, in the saved state and in the live instance alike
};

class NativeAsyncCall {
public:
    Instance* instance = nullptr;
    void* owner = nullptr;               // host owner context passed at instance creation
    TaskId op = 0;                       // identity of the operation; stable across save / restore
    std::vector<ScriptValue> args;       // the logical request
    bool failed = false;
    std::string error;
    void Fail(const std::string& message) { failed = true; error = message; }   // faults the task that started the operation
    bool Complete(const ScriptValue& result = ScriptValue());                   // shorthand for instance->CompleteNativeOp(op, result)
};

struct NativeAsyncInfo {
    uint32_t operationTypeId = 0;        // stable id of the operation type (part of the registry signature)
    uint32_t schemaVersion = 1;          // version of the request / blob layout
    AsyncSavePolicy policy = AsyncSavePolicy::RejectSave;
    std::function<void(NativeAsyncCall&)> start;     // required; owner thread; must not pump the instance. Fail() faults the caller
    std::function<void(NativeAsyncCall&)> cancel;    // optional; the awaiting task was cancelled: stop the work (a later completion is ignored)
    std::function<bool(const NativeAsyncCall&, std::string&)> capture;       // SnapshotAndRestore: serialize the logical request
    std::function<void(NativeAsyncCall&, const std::string&)> restore;       // SnapshotAndRestore: reconnect; Fail() rejects the restore
};

// One accepted handler signature of a callback parameter (canonical type names). A native's callback parameter is declared
// as the type name "callback<void(),void(Entity)>" (the accepted signatures joined by '|'); NativeDecl::Callback builds it.
struct CallbackSig {
    std::vector<std::string> params;
    std::string ret = "void";
    static CallbackSig Parse(const std::string& text);   // "void(Entity<Door>, Entity)"; an empty `params` for "void()"
    std::string Text() const;                            // "void(Entity<Door>,Entity)"
};
// Splits the type name of a callback parameter into its accepted signatures; false when `typeName` is not "callback<...>".
bool ParseCallbackTypeName(const std::string& typeName, std::vector<CallbackSig>& out);

// Optional extras of a native registration: parameter names and default values, signature overrides, callbacks, documentation.
// Registration stays C++-typed (the thunk is generated from the function); this only adds what C++ cannot express.
//   engine.RegisterMethod("Door", "Open", &DoorOpen, NativeInfo(), NativeDecl().Params("speed = 1.0").Doc("Opens the door"));
struct NativeDecl {
    std::vector<std::string> paramNames;      // script parameter names; for a method the receiver is implicit unless the list covers it
    std::vector<std::string> paramDefaults;   // parallel to paramNames: a script constant expression ("1.0", "Direction.Up", "null", "vec3(0, 0, 1)"), "" = required
    std::vector<std::string> paramTypes;      // overrides of the C++-derived type names by parameter index (receiver = 0); "" = keep
    std::string retType;                      // override of the C++-derived result type ("" = keep)
    std::vector<std::vector<CallbackSig>> callbacks;   // by parameter index (receiver = 0); empty = not a callback
    std::string doc, category;
    void (*direct)() = nullptr;               // see Direct()
    std::string directCode;

    // A typed entry for Native AOT code, next to the slot thunk (RegisterRaw; natives registered from a C++ signature get one by themselves).
    // `f` receives the `fn` of the registration, the call context, then one C++ value per argument SLOT: bool, intN_t / uintN_t, float or
    // double for the scalars (an enum is its underlying type), uint64_t for everything else (handles, strings as NativeCall::Str reads them,
    // arrays); a struct argument is its fields one after the other (vec3 = three floats). A result of one slot is returned; for more
    // `f` takes a `Slot* result` right after the call context and returns void. It reports errors with NativeCall::Fail, like any native.
    //   decl.Direct(+[](void (*fn)(), NativeCall& c, uint64_t self, float x, float y, float z) { ... });
    // Ignored (the thunk is used) when the signature does not match the registered script types. Scripts run by the interpreter use the thunk.
    template <class R, class... A> NativeDecl& Direct(R (*f)(void (*)(), NativeCall&, A...));

    // Parameter list in script syntax: "target, speed = 1.0" (names, optional defaults; types come from C++).
    NativeDecl& Params(const std::string& list);
    NativeDecl& Types(std::vector<std::string> types) { paramTypes = std::move(types); return *this; }
    NativeDecl& Returns(std::string type) { retType = std::move(type); return *this; }
    // Marks parameter `index` (receiver = 0) as a callback accepting these handler signatures, e.g. {"void()", "void(Entity<Door>)"}.
    NativeDecl& Callback(size_t index, const std::vector<std::string>& signatures);
    NativeDecl& Doc(std::string text) { doc = std::move(text); return *this; }
    NativeDecl& Category(std::string text) { category = std::move(text); return *this; }
};

struct NativeFunction {
    std::string name;                     // "Sqrt" or "EntityHandle.IsValid" for methods
    std::string signature;                // "Sqrt(float)->float"
    std::vector<std::string> paramTypes;  // canonical script type names
    std::string retType;
    NativeInfo info;
    void (*fn)() = nullptr;
    NativeThunk thunk = nullptr;
    std::shared_ptr<NativeAsyncInfo> async;   // set for asynchronous natives (thunk is unused)
    std::vector<std::string> paramNames;      // parallel to paramTypes (may be shorter); "" = unnamed
    std::vector<std::string> paramDefaults;   // parallel to paramTypes (may be shorter); "" = required
    std::string doc, category;
    size_t declaredNames = 0, acceptedNames = 0;   // names given by NativeDecl::Params vs names that fit the parameters (Engine::ValidateRegistry)
    // Typed entries used by Native AOT code instead of the thunk (no argument slots). Null when the signature has no typed form.
    void (*direct)() = nullptr;               // R (*)(void (*fn)(), NativeCall&, A...) over the canonical C++ types (see NativeDecl::Direct)
    std::string directCode;                   // the canonical types `direct` was made for (detail::CanonCode)
    bool exact = false;                       // `fn` itself is `R (*)(A...)` over the canonical types: it can be called as it is
    // False for the entries of an imported manifest (Engine::ImportManifest): they compile but cannot run.
    bool Implemented() const { return thunk != nullptr || (async && async->start); }
};

struct HandleTypeInfo {
    std::string name;
    bool sendable = false;
    // Persistence adapter (spec 13.5): maps the raw handle to a stable host object
    // identity and back. A handle type without an adapter is not persistable.
    std::function<bool(uint64_t raw, std::string& stableId)> toStable;
    std::function<bool(const std::string& stableId, uint64_t& raw)> fromStable;
    const void* cppKey = nullptr;         // identity of the C++ type (no RTTI needed)
    // Static base chain: the name of the handle type this one converts to implicitly (never the other way round). Empty = no base.
    std::string base;
    // Handle families (`Entity<Door>`): the family name ("Entity") and the member ("Door"); empty for a plain handle type.
    // The family root is the handle type named like the family itself.
    std::string family, member;
    // Whether values of this type can be saved. Set when both adapters are registered; an imported manifest carries it explicitly.
    bool persistable = false;
};

// A host struct registered with Engine::RegisterStruct: a script struct of this name with these fields exists for native signatures.
struct StructTypeInfo {
    struct Field { std::string name, type; };
    std::string name;
    std::vector<Field> fields;
    const void* cppKey = nullptr;
};

// A host enum registered with Engine::RegisterEnum. Snapshots store the enumerator NAME, so values may be renumbered freely.
struct EnumTypeInfo {
    std::string name;
    std::string underlying = "int32";
    bool flags = false;
    std::vector<EnumValue> enumerators;
    // Migration of saved enumerator names: `renames` maps an old saved name to its current enumerator; `fallback`, when set, is the
    // enumerator restored for a saved name that no longer exists (otherwise such a restore fails with a clear message).
    std::map<std::string, std::string> renames;
    std::string fallback;
    const void* cppKey = nullptr;
};

struct EnumOptions {
    bool flags = false;
    std::map<std::string, std::string> renames;
    std::string fallback;
};

struct ExternGlobalInfo {
    std::string name;
    std::string type;
    std::function<bool(NativeCall&, Slot&)> read;
    std::function<bool(NativeCall&, Slot)> write;   // empty = read-only
};

struct NativeRegistry {
    // std::deque: element addresses stay valid when more entries are registered after instances were bound.
    std::deque<NativeFunction> natives;
    std::map<std::string, std::vector<int>> byName;
    std::deque<HandleTypeInfo> handles;
    std::deque<ExternGlobalInfo> externs;
    std::deque<StructTypeInfo> structs;
    std::deque<EnumTypeInfo> enums;
    uint64_t Signature() const;           // deterministic hash of the registered contract
    const NativeFunction* FindBySignature(const std::string& signature) const;
    const HandleTypeInfo* FindHandle(const std::string& name) const;
    const HandleTypeInfo* FindHandleByKey(const void* key) const;
    const ExternGlobalInfo* FindExtern(const std::string& name) const;
    const StructTypeInfo* FindStruct(const std::string& name) const;
    const StructTypeInfo* FindStructByKey(const void* key) const;
    const EnumTypeInfo* FindEnum(const std::string& name) const;
    const EnumTypeInfo* FindEnumByKey(const void* key) const;
    // The registered handle types of a family, root first.
    std::vector<const HandleTypeInfo*> FamilyMembers(const std::string& family) const;
};

// What a native function returns for a script `Result<T, E>` (`std::optional<T>` is the host form of `Option<T>`). T and E are
// the scalar, string or handle types a native can already return; T may be void.
template <class T, class E> struct NativeResult {
    using value_type = T;
    using error_type = E;
    bool ok = false;
    T value{};
    E error{};
    static NativeResult Success(T v) { NativeResult r; r.ok = true; r.value = std::move(v); return r; }
    static NativeResult Failure(E e) { NativeResult r; r.error = std::move(e); return r; }
};
template <class E> struct NativeResult<void, E> {
    using value_type = void;
    using error_type = E;
    bool ok = false;
    E error{};
    static NativeResult Success() { NativeResult r; r.ok = true; return r; }
    static NativeResult Failure(E e) { NativeResult r; r.error = std::move(e); return r; }
};

namespace detail {

template <class T> struct IsStdOptional : std::false_type {};
template <class T> struct IsStdOptional<std::optional<T>> : std::true_type {};
template <class T> struct IsNativeResult : std::false_type {};
template <class T, class E> struct IsNativeResult<NativeResult<T, E>> : std::true_type {};
template <class T> struct IsStdVector : std::false_type {};
template <class T, class A> struct IsStdVector<std::vector<T, A>> : std::true_type {};
template <class T> struct IsStdTuple : std::false_type {};
template <class... Ts> struct IsStdTuple<std::tuple<Ts...>> : std::true_type {};

template <class T> struct TypeKey { static const char tag; };
template <class T> const char TypeKey<T>::tag = 0;

template <class T> constexpr bool IsStringLike =
    std::is_same_v<T, std::string_view> || std::is_same_v<T, const char*> || std::is_same_v<T, std::string>;
template <class T> constexpr bool IsPlainInt = std::is_integral_v<T> && !std::is_same_v<T, bool> &&
    !std::is_same_v<T, char> && !std::is_same_v<T, wchar_t> && !std::is_same_v<T, char16_t> && !std::is_same_v<T, char32_t>;
// A class type that is either a registered host struct (several slots) or a handle type (one slot): decided at run time by the registry.
template <class T> constexpr bool MaybeStruct = std::is_class_v<T> && !IsStringLike<T> && !IsStdVector<T>::value && !IsStdOptional<T>::value &&
                                                !IsNativeResult<T>::value && !IsStdTuple<T>::value && !std::is_same_v<T, FunctionHandle>;
template <class T> constexpr bool AlwaysOneSlot = !MaybeStruct<T> && !IsStdOptional<T>::value && !IsNativeResult<T>::value && !IsStdTuple<T>::value;

template <class T> const char* BuiltinTypeName() {
    if constexpr (std::is_void_v<T>) return "void";
    else if constexpr (std::is_same_v<T, bool>) return "bool";
    else if constexpr (std::is_same_v<T, float>) return "float";
    else if constexpr (std::is_same_v<T, double>) return "double";
    else if constexpr (IsStringLike<T>) return "string";
    else if constexpr (std::is_same_v<T, FunctionHandle>) return "callback";
    else if constexpr (IsPlainInt<T>) {
        if constexpr (std::is_signed_v<T>) {
            if constexpr (sizeof(T) == 1) return "int8"; else if constexpr (sizeof(T) == 2) return "int16";
            else if constexpr (sizeof(T) == 4) return "int32"; else return "int64";
        } else {
            if constexpr (sizeof(T) == 1) return "uint8"; else if constexpr (sizeof(T) == 2) return "uint16";
            else if constexpr (sizeof(T) == 4) return "uint32"; else return "uint64";
        }
    } else return nullptr;   // handle / struct / enum type: resolved through the registry
}

// Layout of a host struct registered with Engine::RegisterStruct. One layout per C++ type (kept in a static): the thunks of every
// engine in the process use it, so a type must be registered with the same fields everywhere.
struct StructLayoutBase {
    std::string name;
    uint32_t slots = 1;
    virtual ~StructLayoutBase() = default;
};
template <class T> struct StructLayout : StructLayoutBase {
    std::vector<std::function<void(NativeCall&, const T&, Slot*)>> write;       // per field, in declaration order; each knows its slot offset
    std::vector<std::function<void(NativeCall&, const Slot*, T&)>> read;
    std::vector<std::function<ScriptValue(const T&)>> toValue;
    std::vector<std::function<void(const ScriptValue&, T&)>> fromValue;
};
template <class T> struct StructReg { static inline std::shared_ptr<StructLayout<T>> layout; };

template <class T> uint32_t SlotCount();
template <class T> Slot ToSlot(NativeCall& call, const T& v);
template <class T> T FromSlot(NativeCall& call, Slot s);
template <class T> void WriteSlots(NativeCall& call, Slot* out, const T& v);
template <class T> T ReadSlots(NativeCall& call, const Slot* in);
template <class T> uint32_t SlotCountOrZero() { if constexpr (std::is_void_v<T>) return 0; else return SlotCount<T>(); }

template <class Tuple, size_t... I> uint32_t TupleSlots(std::index_sequence<I...>) {
    uint32_t n = 0;
    ((n += SlotCount<std::tuple_element_t<I, Tuple>>()), ...);
    return n;
}
template <class T> uint32_t SlotCount() {
    if constexpr (IsStdOptional<T>::value) return 1 + SlotCount<typename T::value_type>();
    else if constexpr (IsNativeResult<T>::value) return 1 + SlotCountOrZero<typename T::value_type>() + SlotCount<typename T::error_type>();
    else if constexpr (IsStdTuple<T>::value) return TupleSlots<T>(std::make_index_sequence<std::tuple_size_v<T>>{});
    else if constexpr (MaybeStruct<T>) { const auto& l = StructReg<T>::layout; return l ? l->slots : 1u; }
    else return 1;
}

template <class T> T FromSlot(NativeCall& call, Slot s) {
    if constexpr (std::is_same_v<T, bool>) return s.B();
    else if constexpr (std::is_same_v<T, float>) return s.F32();
    else if constexpr (std::is_same_v<T, double>) return s.F64();
    else if constexpr (std::is_same_v<T, std::string_view>) return call.Str(s);
    else if constexpr (std::is_same_v<T, const char*>) { static_assert(!sizeof(T*), "use std::string_view for string parameters"); return nullptr; }
    else if constexpr (std::is_same_v<T, std::string>) return std::string(call.Str(s));
    else if constexpr (IsPlainInt<T>) { if constexpr (std::is_signed_v<T>) return static_cast<T>(s.I()); else return static_cast<T>(s.U()); }
    else if constexpr (std::is_enum_v<T>) {
        using U = std::underlying_type_t<T>;
        if constexpr (std::is_signed_v<U>) return static_cast<T>(static_cast<U>(s.I())); else return static_cast<T>(static_cast<U>(s.U()));
    }
    else if constexpr (std::is_same_v<T, FunctionHandle>) { FunctionHandle h; h.index = static_cast<int32_t>(s.I()); return h; }
    else if constexpr (IsStdVector<T>::value) {   // a script T[] argument (borrowed by the caller) is copied into a vector
        using E = typename T::value_type;
        static_assert(!std::is_same_v<E, std::string_view> && !std::is_same_v<E, const char*>, "an array parameter holding strings must be std::vector<std::string>");
        static_assert(std::is_same_v<E, bool> || std::is_arithmetic_v<E> || std::is_same_v<E, std::string> || std::is_enum_v<E> ||
                      (std::is_class_v<E> && std::is_trivially_copyable_v<E> && sizeof(E) <= 8),
                      "native arrays hold numbers, bool, strings, enums or handles");
        std::vector<Slot> raw;
        T out;
        if (!call.ReadArray(s, raw)) { call.Fail("invalid array argument"); return out; }
        out.reserve(raw.size());
        for (const Slot& x : raw) out.push_back(FromSlot<E>(call, x));
        return out;
    }
    else { static_assert(!IsStdOptional<T>::value && !IsNativeResult<T>::value, "Option / Result values are read through ReadSlots");
           static_assert(std::is_trivially_copyable_v<T>, "handle and struct types must be trivially copyable");
           T v{};
           if constexpr (sizeof(T) <= 8) std::memcpy(static_cast<void*>(&v), &s.bits, sizeof(T));
           else call.Fail("a struct of more than 8 bytes is not a registered struct type (Engine::RegisterStruct)");
           return v; }
}
template <class T> Slot ToSlot(NativeCall& call, const T& v) {
    if constexpr (std::is_same_v<T, bool>) return Slot::FromB(v);
    else if constexpr (std::is_same_v<T, float>) return Slot::FromF32(v);
    else if constexpr (std::is_same_v<T, double>) return Slot::FromF64(v);
    else if constexpr (IsStringLike<T>) return call.MakeStr(std::string_view(v));
    else if constexpr (IsPlainInt<T>) { if constexpr (std::is_signed_v<T>) return Slot::FromI(static_cast<int64_t>(v)); else return Slot::FromU(static_cast<uint64_t>(v)); }
    else if constexpr (std::is_enum_v<T>) {
        using U = std::underlying_type_t<T>;
        if constexpr (std::is_signed_v<U>) return Slot::FromI(static_cast<int64_t>(static_cast<U>(v))); else return Slot::FromU(static_cast<uint64_t>(static_cast<U>(v)));
    }
    else if constexpr (std::is_same_v<T, FunctionHandle>) return Slot::FromI(v.index);
    else if constexpr (IsStdVector<T>::value) {   // a script T[]: the strings are interned first, then the array is built once
        using E = typename T::value_type;
        std::vector<Slot> elems;
        elems.reserve(v.size());
        for (size_t i = 0; i < v.size(); ++i) {
            E e = v[i];
            elems.push_back(ToSlot<E>(call, e));
            if (call.failed) return Slot();
        }
        return call.MakeArray(elems.data(), elems.size(), IsStringLike<E>);
    }
    else { static_assert(std::is_trivially_copyable_v<T>, "handle and struct types must be trivially copyable");
           Slot s;
           if constexpr (sizeof(T) <= 8) std::memcpy(&s.bits, &v, sizeof(T));
           else call.Fail("a struct of more than 8 bytes is not a registered struct type (Engine::RegisterStruct)");
           return s; }
}

template <class Tuple, size_t... I> void WriteTuple(NativeCall& call, Slot* out, const Tuple& t, std::index_sequence<I...>) {
    uint32_t pos = 0;
    ((WriteSlots<std::tuple_element_t<I, Tuple>>(call, out + pos, std::get<I>(t)), pos += SlotCount<std::tuple_element_t<I, Tuple>>()), ...);
}
// Writes a value as the slots of its script type: one slot for scalars, strings, handles, enums and arrays; the flattened fields for a
// registered struct; `{$has, $value}` for std::optional<T>, `{$ok, $value, $error}` for NativeResult<T, E> (`{$ok, $error}` when T is
// void), the elements in order for std::tuple. Payloads may themselves be structs, options or tuples.
template <class T> void WriteSlots(NativeCall& call, Slot* out, const T& v) {
    if constexpr (IsStdOptional<T>::value) {
        using U = typename T::value_type;
        out[0] = Slot::FromB(v.has_value());
        if (v.has_value()) WriteSlots<U>(call, out + 1, *v);
        else for (uint32_t i = 0, n = SlotCount<U>(); i < n; ++i) out[1 + i] = Slot();
    } else if constexpr (IsNativeResult<T>::value) {
        using V = typename T::value_type;
        using E = typename T::error_type;
        out[0] = Slot::FromB(v.ok);
        uint32_t pos = 1;
        if constexpr (!std::is_void_v<V>) {
            const uint32_t n = SlotCount<V>();
            if (v.ok) WriteSlots<V>(call, out + pos, v.value); else for (uint32_t i = 0; i < n; ++i) out[pos + i] = Slot();
            pos += n;
        }
        const uint32_t ne = SlotCount<E>();
        if (!v.ok) WriteSlots<E>(call, out + pos, v.error); else for (uint32_t i = 0; i < ne; ++i) out[pos + i] = Slot();
    } else if constexpr (IsStdTuple<T>::value) {
        WriteTuple<T>(call, out, v, std::make_index_sequence<std::tuple_size_v<T>>{});
    } else if constexpr (MaybeStruct<T>) {
        if (const auto& l = StructReg<T>::layout) { for (const auto& w : l->write) w(call, v, out); }
        else out[0] = ToSlot<T>(call, v);
    } else {
        out[0] = ToSlot<T>(call, v);
    }
}

template <class Tuple, size_t... I> Tuple ReadTuple(NativeCall& call, const Slot* in, std::index_sequence<I...>) {
    uint32_t pos = 0;
    return Tuple{[&]() { auto x = ReadSlots<std::tuple_element_t<I, Tuple>>(call, in + pos); pos += SlotCount<std::tuple_element_t<I, Tuple>>(); return x; }()...};
}
template <class T> T ReadSlots(NativeCall& call, const Slot* in) {
    if constexpr (IsStdOptional<T>::value) {
        using U = typename T::value_type;
        if (!in[0].B()) return T();
        return T(ReadSlots<U>(call, in + 1));
    } else if constexpr (IsNativeResult<T>::value) {
        using V = typename T::value_type;
        using E = typename T::error_type;
        if constexpr (std::is_void_v<V>) { return in[0].B() ? T::Success() : T::Failure(ReadSlots<E>(call, in + 1)); }
        else {
            if (in[0].B()) return T::Success(ReadSlots<V>(call, in + 1));
            return T::Failure(ReadSlots<E>(call, in + 1 + SlotCount<V>()));
        }
    } else if constexpr (IsStdTuple<T>::value) {
        return ReadTuple<T>(call, in, std::make_index_sequence<std::tuple_size_v<T>>{});
    } else if constexpr (MaybeStruct<T>) {
        if (const auto& l = StructReg<T>::layout) { T t{}; for (const auto& r : l->read) r(call, in, t); return t; }
        return FromSlot<T>(call, in[0]);
    } else {
        return FromSlot<T>(call, in[0]);
    }
}
template <class T> T ReadArg(NativeCall& call, const Slot* args, size_t& pos) {
    T v = ReadSlots<T>(call, args + pos);
    pos += SlotCount<T>();
    return v;
}

template <class R> void WriteRet(NativeCall& call, Slot* ret, const R& v) { WriteSlots<R>(call, ret, v); }

// Host value <-> C++ type for registered structs and handle types.
template <class T> ScriptValue StructToValueImpl(const T& v) {
    if constexpr (std::is_class_v<T>) {
        if (const auto& l = StructReg<T>::layout) {
            std::vector<ScriptValue> items;
            for (const auto& f : l->toValue) items.push_back(f(v));
            return ScriptValue::Struct(std::move(items));
        }
    }
    static_assert(sizeof(T) <= 8 || std::is_class_v<T>, "unsupported type for ToValue");
    uint64_t bits = 0;
    if constexpr (sizeof(T) <= 8) std::memcpy(&bits, &v, sizeof(T));
    return ScriptValue::Handle(bits);
}
template <class T> T ValueAsStruct(const ScriptValue& val) {
    static_assert(std::is_class_v<T>, "unsupported type for ScriptValue::As");
    T t{};
    if (const auto& l = StructReg<T>::layout) {
        if (val.kind != ScriptValue::Kind::Struct) return t;
        for (size_t k = 0; k < l->fromValue.size(); ++k) l->fromValue[k](val.Item(k), t);
        return t;
    }
    if constexpr (sizeof(T) <= 8) { if (val.kind == ScriptValue::Kind::Handle) std::memcpy(static_cast<void*>(&t), &val.u, sizeof(T)); }
    return t;
}

template <bool WithCall, class R, class... A> struct Thunk {
    using Fn = std::conditional_t<WithCall, R (*)(NativeCall&, A...), R (*)(A...)>;
    template <size_t... I>
    static bool Run(Fn f, NativeCall& call, const Slot* args, Slot* ret, std::index_sequence<I...>) {
        (void)args;
        if constexpr ((AlwaysOneSlot<std::decay_t<A>> && ...)) {   // fast path: one slot per parameter, no layout lookups
            if constexpr (std::is_void_v<R>) {
                if constexpr (WithCall) f(call, FromSlot<std::decay_t<A>>(call, args[I])...);
                else f(FromSlot<std::decay_t<A>>(call, args[I])...);
            } else {
                if constexpr (WithCall) WriteRet<R>(call, ret, f(call, FromSlot<std::decay_t<A>>(call, args[I])...));
                else WriteRet<R>(call, ret, f(FromSlot<std::decay_t<A>>(call, args[I])...));
            }
        } else {   // struct, Option, Result or tuple parameters occupy several slots: read left to right with a running offset
            size_t pos = 0;
            std::tuple<std::decay_t<A>...> t{ReadArg<std::decay_t<A>>(call, args, pos)...};
            if constexpr (std::is_void_v<R>) {
                if constexpr (WithCall) std::apply([&](auto&... x) { f(call, x...); }, t);
                else std::apply([&](auto&... x) { f(x...); }, t);
            } else {
                if constexpr (WithCall) WriteRet<R>(call, ret, std::apply([&](auto&... x) { return f(call, x...); }, t));
                else WriteRet<R>(call, ret, std::apply([&](auto&... x) { return f(x...); }, t));
            }
        }
        (void)ret;
        return !call.failed;
    }
    static bool Invoke(void (*fn)(), NativeCall& call, const Slot* args, Slot* ret) {
        return Run(reinterpret_cast<Fn>(fn), call, args, ret, std::index_sequence_for<A...>{});
    }
};

// ---- typed native entries for Native AOT code -------------------------------------------------------------------------------------------
// The canonical C++ type of a one-slot value: fixed-width integers, bool, float, double; uint64_t (the raw slot) for handles, strings, arrays.
template <class T> constexpr bool IsCanonScalar = std::is_same_v<T, bool> || std::is_same_v<T, float> || std::is_same_v<T, double> || IsPlainInt<T>;
template <class T> struct CanonT {
    static auto Pick() {
        if constexpr (std::is_enum_v<T>) return typename CanonT<std::underlying_type_t<T>>::type{};
        else if constexpr (!IsCanonScalar<T>) return uint64_t{};
        else if constexpr (!IsPlainInt<T>) return T{};
        else if constexpr (std::is_signed_v<T>) {
            if constexpr (sizeof(T) == 1) return int8_t{}; else if constexpr (sizeof(T) == 2) return int16_t{};
            else if constexpr (sizeof(T) == 4) return int32_t{}; else return int64_t{};
        } else {
            if constexpr (sizeof(T) == 1) return uint8_t{}; else if constexpr (sizeof(T) == 2) return uint16_t{};
            else if constexpr (sizeof(T) == 4) return uint32_t{}; else return uint64_t{};
        }
    }
    using type = decltype(Pick());
};
template <> struct CanonT<void> { using type = void; };
template <class T> using Canon = typename CanonT<T>::type;
// One letter per canonical type; '*' = a result of several slots (written through a Slot*).
template <class T> constexpr char CanonCode() {
    if constexpr (std::is_void_v<T>) return 'v';
    else if constexpr (std::is_same_v<T, bool>) return 'b';
    else if constexpr (std::is_same_v<T, float>) return 'f';
    else if constexpr (std::is_same_v<T, double>) return 'd';
    else if constexpr (std::is_same_v<T, Slot*>) return '*';
    else if constexpr (std::is_signed_v<T>) return sizeof(T) == 1 ? 'c' : sizeof(T) == 2 ? 's' : sizeof(T) == 4 ? 'i' : 'l';
    else return sizeof(T) == 1 ? 'C' : sizeof(T) == 2 ? 'S' : sizeof(T) == 4 ? 'I' : 'L';
}
// The same text for the script types of a registered native ("f:ff" for float Max(float, float)); empty when it has no typed form.
std::string CanonCodeOf(const NativeRegistry& reg, const std::vector<std::string>& paramTypes, const std::string& retType);

template <class T> Canon<T> ToCanon(NativeCall& call, const T& v) {
    if constexpr (IsCanonScalar<T> || std::is_enum_v<T>) return static_cast<Canon<T>>(v);
    else return ToSlot<T>(call, v).bits;
}
template <class T> T FromCanon(NativeCall& call, Canon<T> v) {
    if constexpr (IsCanonScalar<T> || std::is_enum_v<T>) return static_cast<T>(v);
    else return FromSlot<T>(call, Slot::FromU(v));
}
template <bool WithCall, class R, class... A> struct DirectThunk {
    using Fn = std::conditional_t<WithCall, R (*)(NativeCall&, A...), R (*)(A...)>;
    static Canon<std::decay_t<R>> Invoke(void (*fn)(), NativeCall& call, Canon<std::decay_t<A>>... a) { return Call(reinterpret_cast<Fn>(fn), call, a...); }
    template <auto F> static Canon<std::decay_t<R>> InvokeStatic(void (*)(), NativeCall& call, Canon<std::decay_t<A>>... a) { return Call(F, call, a...); }

private:
    template <class F> static inline Canon<std::decay_t<R>> Call(F f, NativeCall& call, Canon<std::decay_t<A>>... a) {
        (void)call;
        if constexpr (std::is_void_v<R>) {
            if constexpr (WithCall) f(call, FromCanon<std::decay_t<A>>(call, a)...); else f(FromCanon<std::decay_t<A>>(call, a)...);
        } else {
            if constexpr (WithCall) return ToCanon<std::decay_t<R>>(call, f(call, FromCanon<std::decay_t<A>>(call, a)...));
            else return ToCanon<std::decay_t<R>>(call, f(FromCanon<std::decay_t<A>>(call, a)...));
        }
    }
};
// A registered struct passed by value takes several slots: no typed entry (the thunk reads its layout).
template <class T> bool IsOneSlotNow() {
    if constexpr (std::is_void_v<T> || AlwaysOneSlot<T>) return true;
    else if constexpr (MaybeStruct<T>) return !StructReg<T>::layout;
    else return false;
}
template <bool WithCall, class R, class... A> void SetDirect(NativeFunction& nf) {
    if constexpr ((std::is_void_v<R> || AlwaysOneSlot<std::decay_t<R>> || MaybeStruct<std::decay_t<R>>) && ((AlwaysOneSlot<std::decay_t<A>> || MaybeStruct<std::decay_t<A>>) && ...)) {
        if (!IsOneSlotNow<std::decay_t<R>>() || !(IsOneSlotNow<std::decay_t<A>>() && ...)) return;
        nf.direct = reinterpret_cast<void (*)()>(&DirectThunk<WithCall, R, A...>::Invoke);
        nf.directCode = std::string(1, CanonCode<Canon<std::decay_t<R>>>()) + ":";
        ((nf.directCode += CanonCode<Canon<std::decay_t<A>>>()), ...);
        nf.exact = !WithCall && std::is_same_v<R, Canon<std::decay_t<R>>> && (std::is_same_v<A, Canon<std::decay_t<A>>> && ...);
    }
}

// The canonical script type name of a C++ type (see Engine::RegisterFunction); "<unregistered type>" when the registry does not know it.
template <class T> std::string TypeNameOf(const NativeRegistry& reg);
template <class Tuple, size_t... I> std::string TupleTypeName(const NativeRegistry& reg, std::index_sequence<I...>) {
    std::string s = "(";
    size_t k = 0;
    ((s += (k++ ? ", " : "") + TypeNameOf<std::tuple_element_t<I, Tuple>>(reg)), ...);
    return s + ")";
}
template <class T> std::string TypeNameOf(const NativeRegistry& reg) {
    if constexpr (IsStdOptional<T>::value) return "Option<" + TypeNameOf<typename T::value_type>(reg) + ">";
    else if constexpr (IsNativeResult<T>::value) return "Result<" + TypeNameOf<typename T::value_type>(reg) + ", " + TypeNameOf<typename T::error_type>(reg) + ">";
    else if constexpr (IsStdVector<T>::value) return TypeNameOf<typename T::value_type>(reg) + "[]";
    else if constexpr (IsStdTuple<T>::value) return TupleTypeName<T>(reg, std::make_index_sequence<std::tuple_size_v<T>>{});
    else {
        if (const char* n = BuiltinTypeName<T>()) return n;
        if constexpr (std::is_enum_v<T>) {
            const EnumTypeInfo* e = reg.FindEnumByKey(&TypeKey<T>::tag);
            return e ? e->name : std::string("<unregistered enum type>");
        } else {
            if constexpr (std::is_class_v<T>) { if (const auto& l = StructReg<T>::layout) return l->name; }
            const HandleTypeInfo* h = reg.FindHandleByKey(&TypeKey<T>::tag);
            return h ? h->name : std::string("<unregistered handle type>");
        }
    }
}
}  // namespace detail

namespace detail {
// Host math types (glm::vec3, DirectX::XMFLOAT3, a game's own Vec3): public data members x, y[, z[, w]] of one scalar type.
template <class T> concept HasXY = requires(T t) { t.x; t.y; };
template <class T> concept HasXYZ = HasXY<T> && requires(T t) { t.z; };
template <class T> concept HasXYZW = HasXYZ<T> && requires(T t) { t.w; };
template <class T> using VecScalar = std::remove_cvref_t<decltype(std::declval<T&>().x)>;
}  // namespace detail

template <class R, class... A> NativeDecl& NativeDecl::Direct(R (*f)(void (*)(), NativeCall&, A...)) {
    direct = reinterpret_cast<void (*)()>(f);
    directCode = std::string(1, detail::CanonCode<R>()) + ":";
    ((directCode += detail::CanonCode<A>()), ...);
    if (directCode.compare(0, 3, "v:*") == 0) directCode = "*:" + directCode.substr(3);   // a multi-slot result through `Slot* result`
    return *this;
}

// One field of a host struct (Engine::RegisterStruct): Field("x", &Vec3::x). Fields are laid out in the order they are listed, which
// must be the script struct's declaration order. A field may be a scalar, string, handle, enum or an already registered struct.
template <class T> struct StructFieldSpec {
    std::string name;
    uint32_t slots = 1;
    std::function<std::string(const NativeRegistry&)> typeName;
    std::function<void(detail::StructLayout<T>&, uint32_t)> install;
};
template <class T, class M> StructFieldSpec<T> Field(std::string name, M T::*member) {
    StructFieldSpec<T> f;
    f.name = std::move(name);
    f.slots = detail::SlotCount<M>();
    f.typeName = [](const NativeRegistry& r) { return detail::TypeNameOf<M>(r); };
    f.install = [member](detail::StructLayout<T>& l, uint32_t off) {
        l.write.push_back([member, off](NativeCall& c, const T& v, Slot* out) { detail::WriteSlots<M>(c, out + off, v.*member); });
        l.read.push_back([member, off](NativeCall& c, const Slot* in, T& v) { v.*member = detail::ReadSlots<M>(c, in + off); });
        l.toValue.push_back([member](const T& v) { return ToValue(v.*member); });
        l.fromValue.push_back([member](const ScriptValue& sv, T& v) { v.*member = sv.template As<M>(); });
    };
    return f;
}

// A field reached through a getter and a setter instead of a data member: the script-visible type is M, whatever the host stores.
// This maps host types whose layout differs from the script struct (double-precision vectors onto the float `vec3`, accessor-based
// math types, differently named members):
//   FieldAccessor<float>("x", [](const FVector& v) { return float(v.X); }, [](FVector& v, float f) { v.X = f; })
template <class M, class T, class G, class S> StructFieldSpec<T> FieldAccessor(std::string name, G get, S set) {
    StructFieldSpec<T> f;
    f.name = std::move(name);
    f.slots = detail::SlotCount<M>();
    f.typeName = [](const NativeRegistry& r) { return detail::TypeNameOf<M>(r); };
    f.install = [get, set](detail::StructLayout<T>& l, uint32_t off) {
        l.write.push_back([get, off](NativeCall& c, const T& v, Slot* out) { detail::WriteSlots<M>(c, out + off, static_cast<M>(get(v))); });
        l.read.push_back([set, off](NativeCall& c, const Slot* in, T& v) { set(v, detail::ReadSlots<M>(c, in + off)); });
        l.toValue.push_back([get](const T& v) { return ToValue(static_cast<M>(get(v))); });
        l.fromValue.push_back([set](const ScriptValue& sv, T& v) { set(v, sv.template As<M>()); });
    };
    return f;
}

// ---------------------------------------------------------------------------
// Snapshots, migrations, save preparation (spec sections 10.13-10.16, 17)
// ---------------------------------------------------------------------------
struct Snapshot { std::vector<uint8_t> bytes; };

struct SavedValue {
    enum class Kind : uint8_t { Bool, Int, UInt, Float, Double, String, Enum, Handle, Task, Void, Array, Struct };
    Kind kind = Kind::Void;
    std::string type;        // canonical type name
    int64_t i = 0;
    uint64_t u = 0;
    double d = 0;
    std::string s;           // string value / enumerator name / stable handle identity
    std::vector<SavedValue> items;   // Array: the scalar leaves of every element, element after element (u = length); Struct: the leaves of the value
};

struct SavedGlobal { std::string id; SavedValue value; };
struct SavedField { std::string id; SavedValue value; };

struct SavedTask {
    TaskId id = 0, parent = 0;
    std::string function;                 // stable function id
    TaskState state = TaskState::Queued;
    std::string continuation;             // continuation id when waiting/ready
    std::vector<SavedField> fields;       // live frame fields (params when queued)
    WaitKind wait = WaitKind::None;
    double remaining = 0;                 // timer: remaining simulation seconds; frames: remaining frames
    TaskId awaited = 0;
    uint64_t seq = 0;
    std::vector<std::string> defers;      // active cleanup ids, outermost first
    bool hasResult = false;
    SavedValue result;
    std::string faultMessage;
    bool hasPending = false;              // result delivered to a waiting task but not yet consumed
    SavedValue pending;
    std::string pendingFault;
    // native async operation (empty `nativeSig` = an ordinary task); `function` then holds "native:<signature>"
    std::string nativeSig;
    uint32_t opTypeId = 0, opSchema = 0;
    uint8_t opPolicy = 0;                 // AsyncSavePolicy at save time
    std::vector<SavedValue> request;      // RestartOnLoad: the arguments
    bool hasBlob = false;                 // SnapshotAndRestore: the host's serialized logical request
    std::string blob;
    // multi-slot results / pending values are saved leaf by leaf (`result` / `pending` then stay empty)
    std::vector<SavedValue> resultLeaves, pendingLeaves;
};

struct SnapshotData {
    uint32_t formatVersion = kSnapshotFormatVersion;
    std::string moduleId;
    uint32_t scriptStateVersion = 1;
    uint64_t sourceHash = 0;
    uint64_t registrySignature = 0;
    std::string instanceId;
    std::string ownerPersistentId;
    double simTime = 0;
    uint64_t nextTaskId = 1;
    uint64_t nextSeq = 1;
    std::vector<SavedGlobal> globals;
    std::vector<SavedTask> tasks;         // ascending id
    std::vector<TaskId> readyOrder;       // deterministic queue order

    // Helpers for migration steps (tagged-data transforms only).
    bool RenameGlobal(const std::string& oldId, const std::string& newId);
    bool RemoveGlobal(const std::string& id);
    bool RenameFunction(const std::string& oldId, const std::string& newId);
    bool RenameContinuation(const std::string& function, const std::string& oldId, const std::string& newId);
    bool RenameField(const std::string& function, const std::string& oldId, const std::string& newId);
    bool ConvertGlobal(const std::string& id, const std::function<bool(SavedValue&)>& fn);
    SavedGlobal* FindGlobal(const std::string& id);
};

bool EncodeSnapshot(const SnapshotData& data, Snapshot& out);
bool DecodeSnapshot(const Snapshot& snap, SnapshotData& out, std::string& error);
std::string DescribeSnapshot(const SnapshotData& data);   // save-state inspector text

struct MigrationStep {
    std::string name;
    uint32_t fromVersion = 0, toVersion = 0;
    std::function<bool(SnapshotData&, std::string& error)> apply;   // deterministic, bounded, side-effect free
};

class MigrationRegistry {
public:
    void Add(MigrationStep step);
    // Builds the consecutive chain from -> to; fails when a link is missing.
    bool Plan(uint32_t from, uint32_t to, std::vector<const MigrationStep*>& chain, std::string& error) const;
private:
    std::vector<MigrationStep> steps_;
};

enum class IncompatibleTaskPolicy : uint8_t { FailRestore, CancelTask };

struct SaveBlocker { TaskId taskId = 0; std::string function; std::string reason; };
struct SaveOptions { double deadlineSeconds = 0; };   // simulation seconds; 0 = no deadline

class SaveTicket {
public:
    enum class State : uint8_t { Preparing, Ready, Failed, Taken };
    State GetState() const { return state_; }
    const std::vector<SaveBlocker>& Blockers() const { return blockers_; }
    // Notification driven: invoked from the owner thread when the state leaves Preparing.
    void OnReady(std::function<void(SaveTicket&)> callback);
    bool TakeSnapshot(Snapshot& out, std::string& error);
private:
    friend class Instance;
    Instance* instance_ = nullptr;
    State state_ = State::Preparing;
    std::vector<SaveBlocker> blockers_;
    std::vector<std::function<void(SaveTicket&)>> callbacks_;
    double deadline_ = 0;
    double elapsed_ = 0;
    void Notify();
};

// ---------------------------------------------------------------------------
// Instances
// ---------------------------------------------------------------------------
struct InstanceLimits {
    // Budgets are measured in "ticks": one tick per loop back-edge or call. This bounds every
    // possible infinite loop or runaway recursion while keeping the interpreter's hot path free of
    // per-instruction accounting.
    uint64_t maxTicksPerCall = 10000000;
    uint64_t maxTicksPerTaskSegment = 1000000;
    uint64_t maxTicksPerUpdate = 10000000;
    uint32_t maxCallDepth = 256;
    uint32_t maxStackSlots = 1u << 20;
    uint32_t maxTasks = 4096;
    uint32_t maxDynamicStrings = 65536;
    uint32_t maxStringBytes = 1u << 20;
    uint32_t retainedFinishedRootTasks = 256;
    uint32_t maxArraySlots = 1u << 22;       // total 8-byte slots live in dynamic arrays (exceeding it faults the script)
};

struct InstanceDesc {
    std::string instanceId = "instance";                       // stable instance identity
    std::string ownerPersistentId;                             // stable owner object identity
    void* ownerContext = nullptr;                              // handed back to natives via NativeCall::owner
    std::map<std::string, ScriptValue> overrides;              // asset overrides for [Expose]d globals
    InstanceLimits limits;
};

template <class T> class GlobalRef;
template <class Sig> class Function;

class Engine;
namespace detail { struct InstanceAccess; }

class Instance {
public:
    ~Instance();
    Instance(const Instance&) = delete;
    Instance& operator=(const Instance&) = delete;

    const Module& GetModule() const { return *module_; }
    const std::string& InstanceId() const { return desc_.instanceId; }

    // Lifecycle entry points (all optional in the script).
    CallResult Start();                  // OnStart(); not invoked for restored instances
    void Update(double deltaTime);       // OnUpdate(float) if present, then UpdateCoroutines
    void Stop();                         // shutdown order of spec 10.12 / plan 13.5

    // Synchronous execution: runs to completion or fault. Coroutines are started with StartCoroutine.
    CallResult CallValues(std::string_view function, const std::vector<ScriptValue>& args);
    template <class... A> CallResult Call(std::string_view function, A&&... args) {
        return CallValues(function, std::vector<ScriptValue>{ToValue(std::forward<A>(args))...});
    }
    CallResult StartCoroutineValues(std::string_view function, const std::vector<ScriptValue>& args, TaskId* outTask);

    // Fast host -> script path: resolve once, call many times. The name may be a plain name (must be unique, i.e. not
    // overloaded) or a full stable id. Returns an invalid handle when the function is unknown or ambiguous.
    FunctionHandle Find(std::string_view nameOrStableId) const;
    // What a FunctionHandle names: a callback received by a native (see NativeDecl::Callback) is stored by its stable id
    // ("Name(params)->ret"), never by index; Find(id) turns it back into a handle, also in a restored instance.
    const FunctionInfo* GetFunction(FunctionHandle fn) const;
    std::string FunctionId(FunctionHandle fn) const;
    CallResult InvokeValues(FunctionHandle fn, const ScriptValue* args, size_t count);
    template <class... A> CallResult Invoke(FunctionHandle fn, A&&... args) {
        ScriptValue values[sizeof...(A) ? sizeof...(A) : 1] = {ToValue(std::forward<A>(args))...};
        return InvokeValues(fn, values, sizeof...(A));
    }
    CallResult StartCoroutineValues(FunctionHandle fn, const ScriptValue* args, size_t count, TaskId* outTask);

    // Typed, allocation-free host -> script calls. Bind checks the C++ signature against the script function once;
    // calling the returned Function converts the arguments straight to slots (no ScriptValue, no CallResult).
    // A fault or misuse makes the call return std::nullopt (false for void); the fault is in Faults() and goes to the
    // fault handler. Supported argument/result types: bool, integers, float, double, std::string_view / std::string
    // (arguments and std::string results) and registered handle types.
    //   auto add = inst->Bind<int32_t(int32_t, int32_t)>("Add");  std::optional<int32_t> r = add(1, 2);
    template <class Sig> Function<Sig> Bind(std::string_view nameOrStableId, std::string* error = nullptr);
    bool InvokeSlots(FunctionHandle fn, const Slot* args, size_t count, Slot* ret);   // false: fault / misuse
    bool InternString(std::string_view text, Slot& out);                               // for string arguments to InvokeSlots
    std::string StringValue(Slot s) const;                                             // for string results of InvokeSlots
    template <class... A> CallResult StartCoroutine(TaskId* outTask, FunctionHandle fn, A&&... args) {
        ScriptValue values[sizeof...(A) ? sizeof...(A) : 1] = {ToValue(std::forward<A>(args))...};
        return StartCoroutineValues(fn, values, sizeof...(A), outTask);
    }
    template <class... A> CallResult StartCoroutine(TaskId* outTask, std::string_view function, A&&... args) {
        return StartCoroutineValues(function, std::vector<ScriptValue>{ToValue(std::forward<A>(args))...}, outTask);
    }

    // Owner-thread cooperative scheduler pump (spec 10.8). Never creates threads.
    void UpdateCoroutines(double deltaTime);
    void CancelCoroutine(TaskId id);
    void CancelAllCoroutines();
    bool GetTask(TaskId id, TaskInfo& out) const;
    std::vector<TaskInfo> ListTasks() const;
    size_t ActiveTaskCount() const;

    // Native asynchronous operations (see NativeAsyncInfo). Owner thread only. `op` is NativeAsyncCall::op.
    // Both return false (and change nothing) when the operation no longer exists: already finished, cancelled with its
    // task, or never started - so a late or duplicate completion is harmless.
    bool CompleteNativeOp(TaskId op, const ScriptValue& result = ScriptValue());
    bool FailNativeOp(TaskId op, const std::string& message);
    size_t PendingNativeOpCount() const;

    // Globals (typed, checked).
    bool GetGlobalValue(std::string_view name, ScriptValue& out, std::string* error = nullptr) const;
    bool SetGlobalValue(std::string_view name, const ScriptValue& value, std::string* error = nullptr);
    template <class T> GlobalRef<T> GetGlobal(std::string_view name);

    // Faults are also reported to the host instead of terminating anything.
    void SetFaultHandler(std::function<void(const Fault&)> handler) { faultHandler_ = std::move(handler); }
    const std::vector<Fault>& Faults() const { return faults_; }
    uint64_t TicksExecuted() const { return ticks_; }
    double SimulationTime() const { return simTime_; }
    bool IsStopped() const { return stopped_; }

    // Save / restore.
    std::shared_ptr<SaveTicket> BeginSavePreparation(const SaveOptions& options = SaveOptions());
    bool CaptureSnapshot(Snapshot& out, std::vector<SaveBlocker>* blockers, std::string* error);
    bool CaptureData(SnapshotData& out, std::vector<SaveBlocker>* blockers, std::string* error);

    // Internal (used by the VM and snapshot code).
    struct Impl;
    Impl* GetImpl() { return impl_.get(); }
    const Impl* GetImpl() const { return impl_.get(); }

private:
    friend class Engine;
    friend class SaveTicket;
    friend struct detail::InstanceAccess;
    template <class R, class... A> Function<R(A...)> BindImpl(R (*)(A...), std::string_view name, std::string* error);
    Instance();
    void EvaluateTickets(double dt);
    std::shared_ptr<const Module> module_;
    Engine* engine_ = nullptr;
    InstanceDesc desc_;
    std::unique_ptr<Impl> impl_;
    std::function<void(const Fault&)> faultHandler_;
    std::vector<Fault> faults_;
    uint64_t ticks_ = 0;
    double simTime_ = 0;
    bool stopped_ = false;
    bool hasStarted_ = false;
    std::vector<std::shared_ptr<SaveTicket>> tickets_;
};

template <class T> class GlobalRef {
public:
    GlobalRef() = default;
    bool Valid() const { return instance_ != nullptr; }
    T Get() const { ScriptValue v; instance_->GetGlobalValue(name_, v); return v.As<T>(); }
    bool Set(const T& value, std::string* error = nullptr) { return instance_->SetGlobalValue(name_, ToValue(value), error); }
private:
    friend class Instance;
    Instance* instance_ = nullptr;
    std::string name_;
};

template <class T> GlobalRef<T> Instance::GetGlobal(std::string_view name) {
    GlobalRef<T> ref;
    ScriptValue probe;
    if (GetGlobalValue(name, probe)) { ref.instance_ = this; ref.name_ = std::string(name); }
    return ref;
}

// ---------------------------------------------------------------------------
// Compiler options and engine
// ---------------------------------------------------------------------------
struct CompileOptions {
    std::string moduleId = "module";
    uint32_t scriptStateVersion = 1;
    bool debug = true;                       // defines SCRIPT_DEBUG (else SCRIPT_RELEASE), keeps debug info
    int optLevel = 1;                        // 0: bytecode exactly as generated; 1: inlining of small functions, copy propagation, dead code removal
    std::vector<std::pair<std::string, std::string>> defines;
    IIncludeResolver* resolver = nullptr;    // may be null when the root has no includes
    uint32_t maxIncludeDepth = 64;
    uint32_t maxMacroDepth = 64;
    uint64_t maxExpandedTokens = 4000000;
};

// One `#include` the compiler resolved through the host's IIncludeResolver, in the order the preprocessor asked (builtin libraries are
// not recorded: their text is part of the registry fingerprint). Native AOT stores these to prove that the includes of a script still
// resolve to the same files with the same contents.
struct IncludeRecord {
    IncludeRequest request;       // exactly what the preprocessor asked the resolver for
    std::string resolvedPath;     // SourceFile::path the resolver returned
    uint64_t hash = 0;            // HashString of the text it returned (Dependency::hash)
};

struct CompileResult {
    bool ok = false;
    std::shared_ptr<const Module> module;
    std::vector<Diagnostic> diagnostics;
    std::vector<Dependency> dependencies;
    std::vector<IncludeRecord> includes;     // every include resolved through the host resolver (also filled by a Native AOT hit)
    bool nativeAot = false;                  // the module came from the Native AOT table (rscript_aot.h), not from the compiler
    bool HasErrors() const;
    std::string FormatDiagnostics() const;
};

struct RestoreOptions {
    InstanceDesc desc;                       // owner context, limits (instance id comes from the snapshot)
    IncompatibleTaskPolicy policy = IncompatibleTaskPolicy::FailRestore;
    bool invokeAfterRestore = true;
};

struct RestoreResult {
    bool ok = false;
    std::vector<std::string> errors;
    std::unique_ptr<Instance> instance;      // published only when ok
};

// Threading abstraction. rscript never creates threads, never locks and never waits on its own: the
// engine implements this interface however its platform allows. A platform without threads
// implements ParallelFor as a plain loop that calls `fn` in place.
class IThreadPool {
public:
    virtual ~IThreadPool() = default;
    // Calls fn(user, i) exactly once for every i in [0, count) and returns only after all calls have
    // finished. Calls may run concurrently and in any order; the calling thread may participate.
    virtual void ParallelFor(uint32_t count, void (*fn)(void* user, uint32_t index), void* user) = 0;
    // Number of threads that can make progress concurrently (1 = inline execution).
    virtual uint32_t Concurrency() const { return 1; }
};

// ---------------------------------------------------------------------------
// Math conventions
// ---------------------------------------------------------------------------
// The host decides the coordinate conventions of the standard math libraries (<math>, <math/vector>, <math/quaternion>,
// <math/matrix>, <math/convention>, <math/interpolation>) so that scripts fit the engine's 3D space, including custom ones.
// Set it with Engine::SetMathConvention before compiling any script; the libraries are generated from it. Scripts see the
// choice through WorldRight()/WorldUp()/WorldForward(), HANDEDNESS, ANGLE_TO_RAD and the layout of mat3/mat4.
struct MathConvention {
    struct Axis { float x = 0, y = 0, z = 0; };
    // World-space directions of the semantic axes. Must be unit length and mutually perpendicular (any orthonormal frame is
    // accepted, including rotated ones). Handedness follows from them: HANDEDNESS is +1 when right . (up x forward) > 0
    // (a left-handed frame such as x right, y up, z forward) and -1 otherwise (x right, y up, -z forward).
    Axis right{1, 0, 0}, up{0, 1, 0}, forward{0, 0, -1};
    // Unit of every angle that crosses the library API (rotations, Euler angles, FOV, Angle(), DeltaAngle(), ...).
    enum class AngleUnit : uint8_t { Radians, Degrees } angles = AngleUnit::Radians;
    // Direction of positive angles. Standard: the usual formulas (rotating by +a about +Y maps +Z to +X, about +Z maps +X to +Y).
    // Reversed: every angle is negated (for engines whose positive rotation is the opposite way round).
    enum class RotationSense : uint8_t { Standard, Reversed } rotation = RotationSense::Standard;
    // Order in which the three axis rotations of an Euler triple (x, y, z) are applied: XYZ means x first, then y, then z.
    enum class EulerOrder : uint8_t { XYZ, XZY, YXZ, YZX, ZXY, ZYX } eulerOrder = EulerOrder::XYZ;
    // ColumnVectors: v' = M * v, mat3/mat4 are structs of columns c0..c3 (column-major), `a * b` applies b first.
    // RowVectors:    v' = v * M, mat3/mat4 are structs of rows r0..r3 (row-major),       `a * b` applies a first.
    enum class MatrixLayout : uint8_t { ColumnVectors, RowVectors } matrices = MatrixLayout::ColumnVectors;
    // Clip-space depth range of Mat4Perspective / Mat4Orthographic.
    enum class ClipDepth : uint8_t { MinusOneToOne, ZeroToOne } clipDepth = ClipDepth::MinusOneToOne;
    // Direction the camera looks along in view space (the result space of Mat4LookAt, input of the projections).
    enum class ViewForward : uint8_t { NegativeZ, PositiveZ } viewForward = ViewForward::NegativeZ;

    bool Validate(std::string& error) const;          // orthonormality of the axes
    float Handedness() const;                         // +1 left-handed frame, -1 right-handed frame
    std::string Describe() const;                     // e.g. "right=+x up=+y forward=-z radians standard xyz column-vectors clip=-1..1 view=-z"

    // Presets (all radians, standard rotation sense, XYZ Euler order, column vectors, depth -1..1, view looks down -Z):
    static MathConvention RightHandedYUp();           // x right, y up, -z forward (OpenGL, glTF, Godot)  [the default]
    static MathConvention LeftHandedYUp();            // x right, y up, +z forward (Unity-style axes); set degrees / ZXY for Unity
    static MathConvention RightHandedZUp();           // x right, y forward, z up (Blender-style)
    static MathConvention LeftHandedZUp();            // x forward, y right, z up (Unreal-style axes)
};

// ---------------------------------------------------------------------------
// Language service (editors, node graphs): questions answered by the real checker
// ---------------------------------------------------------------------------
// Created by Engine::CreateLanguageService from a prelude source (the API declarations plus the includes of a script). It owns the
// analysed prelude and answers type questions through the same code the compiler uses, so an editor cannot accept what the compiler
// rejects. Types are canonical type names ("int32", "vec3", "Entity<Door>", "Option<float>", "float[]"); the pseudo type "null" stands
// for the null literal. All answers need no file system access (includes go through CompileOptions::resolver).
struct LsParam { std::string name, type, defaultText; };
struct LsFunction {
    std::string name, stableId, ret;
    std::vector<LsParam> params;
    bool native = false, async = false, coroutine = false;
    std::string file;               // declaring source (script functions)
    uint32_t line = 0;
    std::string doc, category;      // natives
};
struct LsStruct { std::string name; std::vector<LsParam> fields; std::string file; uint32_t line = 0; bool native = false; };
struct LsEnum { std::string name, underlying; bool flags = false, native = false; std::vector<EnumValue> values; std::string file; uint32_t line = 0; };
struct LsGlobal { std::string name, type; uint32_t flags = 0; std::string file; uint32_t line = 0; };
struct LsDeclarations {
    std::vector<LsFunction> functions;   // script functions of the prelude and its includes, then the registered natives
    std::vector<LsStruct> structs;
    std::vector<LsEnum> enums;
    std::vector<LsGlobal> globals;
};
struct LsMember {
    std::string name;          // as written after the dot: "Open", or "OnOpen.Subscribe" for a group member
    std::string declaredIn;    // the handle type that registers it ("Entity" for a member inherited by Entity<Door>)
    LsFunction function;       // the native; its first parameter is the receiver
};
struct LsMembers {
    std::vector<LsMember> members;      // most derived type first, then its bases; an inherited member shadowed by a derived one is omitted
    std::vector<std::string> groups;    // names of the dotted groups ("OnOpen"): `h.OnOpen` alone is not a value
    std::vector<std::string> bases;     // the static base chain, nearest first
};
struct LsCall {
    bool ok = false;
    std::string error;                  // why the call does not resolve; candidates are listed in `candidates`
    std::vector<std::string> candidates;
    LsFunction function;                // the chosen overload (native or script function)
    std::vector<std::string> argTypes;  // the parameter types the arguments convert to (defaults included)
    std::string result;                 // result type of the call ("void" for none)
};

class LanguageService {
public:
    ~LanguageService();
    LanguageService(const LanguageService&) = delete;
    LanguageService& operator=(const LanguageService&) = delete;

    bool Ok() const;                                           // the prelude compiled without errors
    std::vector<std::pair<std::string, std::string>> ExcludedNatives() const;   // natives left out because a type is not registered: (name, reason)
    const std::vector<Diagnostic>& Diagnostics() const;        // diagnostics of the prelude
    std::vector<std::string> Dependencies() const;             // the prelude's source files (includes)

    // A spelling such as "Entity< Door >" -> its canonical name; false (and `error`) for an unknown type.
    bool CanonicalType(const std::string& type, std::string& canonical, std::string* error = nullptr);
    // Implicit conversion: widening numbers, handle upcasts, `null` to a handle, T[] to a span, ...
    bool IsImplicitlyConvertible(const std::string& from, const std::string& to, std::string* why = nullptr);
    // Result type of `lhs op rhs` / `op operand` for the operator spelled "+", "==", "&&", "!", "-", "~" ..., including operator
    // overloads declared in the prelude and the conversions the compiler applies to the operands.
    bool BinaryResult(const std::string& op, const std::string& lhs, const std::string& rhs, std::string& result, std::string* error = nullptr);
    bool UnaryResult(const std::string& op, const std::string& operand, std::string& result, std::string* error = nullptr);
    // `name(args)` for a script function or native. `name` may carry explicit type arguments: "FindEntityByLevelId<Door>".
    bool ResolveCall(const std::string& name, const std::vector<std::string>& argTypes, LsCall& out);
    // `receiver.member(args)`: the member is looked up in the receiver's handle type and its static bases; `member` may be dotted
    // ("OnOpen.Subscribe") or carry type arguments ("As<Door>").
    bool ResolveMethod(const std::string& receiverType, const std::string& member, const std::vector<std::string>& argTypes, LsCall& out);
    // Answers are memoized per question (the prelude never changes), so repeated redraw queries cost a hash lookup. The cache is
    // bounded; ClearCache() is only needed after the registry changed under a live service.
    struct CacheStats { size_t hits = 0, misses = 0, entries = 0; };
    CacheStats Stats() const;
    void ClearCache();
    LsDeclarations Declarations() const;
    // Methods, dotted groups and bases of a handle type, inherited members included.
    LsMembers MembersOf(const std::string& handleType) const;

    struct Impl;
private:
    friend class Engine;
    LanguageService();
    std::unique_ptr<Impl> impl_;
};

// Result of running a script thread (the interpreter and native AOT bodies): Completed = the entry frame returned, Suspended = waiting
// (await / sleep), Faulted = a fault was raised, NeedsOwner = a worker thread hit an owner-only operation and hands the task back.
enum class RunStatus : uint8_t { Completed, Suspended, Faulted, NeedsOwner };

enum class LogSeverity : uint8_t { Info, Warning, Error };
using LogCallback = std::function<void(LogSeverity, const std::string&)>;

// Merges two JSON objects with disjoint keys into one file: `editorApi` (the node editor's {"functions", "events", ...}) and `manifest`
// (Engine::ExportManifest). The result starts with "schema": 2 and is laid out one array element per line, so it diffs well. Both
// loaders (rgraph::Library::LoadFunctionsJson and Engine::ImportManifest) ignore the keys they do not know, so the merged file is
// a valid input for each. Returns an empty string and fills `error` when an input is not an object or the key sets overlap.
std::string MergeApiJson(const std::string& editorApi, const std::string& manifest, std::string* error = nullptr);

class Engine {
public:
    Engine();                                // registers the standard scalar math natives
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    // --- native registration -------------------------------------------------
    // Parameters and results may be bool, integers, float, double, std::string_view / std::string, registered handle types (also
    // family members), registered structs (RegisterStruct), registered enums (RegisterEnum), std::vector<T> of those scalars and
    // handles (a script T[]), std::optional<T> (Option<T>), NativeResult<T, E> (Result<T, E>) and std::tuple<...> (a tuple), the
    // latter three over any of these. A callback parameter is an rscript::FunctionHandle declared with NativeDecl::Callback.
    // `decl` adds parameter names and defaults, type overrides (e.g. "Entity<Door>" when one C++ type serves a whole family) and docs.
    template <class R, class... A>
    void RegisterFunction(const std::string& name, R (*fn)(A...), NativeInfo info = NativeInfo(), NativeDecl decl = NativeDecl()) {
        AddNative<false, R, A...>(name, reinterpret_cast<void (*)()>(fn), info, std::move(decl), false);
    }
    template <class R, class... A>
    void RegisterFunction(const std::string& name, R (*fn)(NativeCall&, A...), NativeInfo info = NativeInfo(), NativeDecl decl = NativeDecl()) {
        AddNative<true, R, A...>(name, reinterpret_cast<void (*)()>(fn), info, std::move(decl), false);
    }
    // The same with the function as a template argument: engine.RegisterFunction<&PlayerX>("PlayerX"). Script code compiled ahead of time
    // (Native AOT) then reaches the function through one indirect call whatever its parameter types are, and the host compiler can inline the
    // function into the adapter. Prefer it for small functions that scripts call often.
    template <auto Fn>
    void RegisterFunction(const std::string& name, NativeInfo info = NativeInfo(), NativeDecl decl = NativeDecl()) {
        AddStatic<Fn>(name, Fn, info, std::move(decl), false);
    }
    template <auto Fn>
    void RegisterMethod(const std::string& typeName, const std::string& name, NativeInfo info = NativeInfo(), NativeDecl decl = NativeDecl()) {
        AddStatic<Fn>(typeName + "." + name, Fn, info, std::move(decl), true);
    }
    // A native with an explicit signature and a hand-written thunk, for hosts that describe their API at run time (one reflection table
    // instead of one C++ function per native). `paramTypes` are canonical script type names (the receiver first for a method) and `retType`
    // the result type. `fn` is not called by the engine: it is handed back to the thunk as its first argument, so a host can pass a pointer to
    // its own description through it (reinterpret_cast). Argument and result slots follow the same layout as a typed native.
    void RegisterRaw(const std::string& name, std::vector<std::string> paramTypes, const std::string& retType, NativeThunk thunk, void (*fn)(),
                     NativeInfo info = NativeInfo(), NativeDecl decl = NativeDecl(), bool method = false) {
        NativeFunction nf;
        nf.name = name;
        nf.info = info;
        if (info.pure) { nf.info.domain = ThreadDomain::Any; nf.info.effects = kFxNone; nf.info.deterministic = true; }
        nf.fn = fn;
        nf.thunk = thunk;
        nf.retType = retType;
        nf.paramTypes = std::move(paramTypes);
        FinishNative(std::move(nf), std::move(decl), method);
    }
    // Member-call sugar: `h.Name(args)` resolves to the native "Type.Name" with h as first argument. `typeName` is the script name
    // of the handle type ("Entity", "Entity<Door>"); a call through a derived handle searches its static base chain. `name` may
    // be dotted ("OnOpen.Subscribe") for `h.OnOpen.Subscribe(args)` and may carry type arguments ("As<Door>" for `h.As<Door>()`).
    template <class R, class... A>
    void RegisterMethod(const std::string& typeName, const std::string& name, R (*fn)(A...), NativeInfo info = NativeInfo(), NativeDecl decl = NativeDecl()) {
        AddNative<false, R, A...>(typeName + "." + name, reinterpret_cast<void (*)()>(fn), info, std::move(decl), true);
    }
    template <class R, class... A>
    void RegisterMethod(const std::string& typeName, const std::string& name, R (*fn)(NativeCall&, A...), NativeInfo info = NativeInfo(), NativeDecl decl = NativeDecl()) {
        AddNative<true, R, A...>(typeName + "." + name, reinterpret_cast<void (*)()>(fn), info, std::move(decl), true);
    }
    // Asynchronous natives (types are canonical script type names such as "int32", "string", a registered handle type, a struct,
    // "Option<vec3>" or "(int32, string)"; `resultType` is the type of `await Name(args)`, "void" for none). Method form: "Type.Name"
    // with the receiver first. Completion values are ScriptValues (ScriptValue::Some(...), ScriptValue::Struct({...}), ToValue(vec)).
    void RegisterAsync(const std::string& name, std::vector<std::string> paramTypes, const std::string& resultType,
                       NativeAsyncInfo info, NativeInfo nativeInfo = NativeInfo(), NativeDecl decl = NativeDecl()) {
        NativeFunction nf;
        nf.name = name;
        nf.paramTypes = std::move(paramTypes);
        nf.retType = resultType;
        nf.info = nativeInfo;
        nf.async = std::make_shared<NativeAsyncInfo>(std::move(info));
        FinishNative(std::move(nf), std::move(decl), name.find('.') != std::string::npos);
    }
    void RegisterAsyncMethod(const std::string& typeName, const std::string& name, std::vector<std::string> paramTypes,
                             const std::string& resultType, NativeAsyncInfo info, NativeInfo nativeInfo = NativeInfo(), NativeDecl decl = NativeDecl()) {
        RegisterAsync(typeName + "." + name, std::move(paramTypes), resultType, std::move(info), nativeInfo, std::move(decl));
    }
    template <class T>
    void RegisterHandleType(const std::string& name, HandleTypeInfo info = HandleTypeInfo()) {
        static_assert(std::is_trivially_copyable_v<T> && sizeof(T) <= 8, "handle types must be trivially copyable and <= 8 bytes");
        info.name = name;
        info.cppKey = &detail::TypeKey<T>::tag;
        AddHandle(std::move(info));
    }
    // Handle families: `Entity` is the root (script type `Entity`), members are `Entity<Door>` ... A member converts implicitly to
    // its base (`baseMember`; empty = the root) and never the other way round; methods registered for a base are found through
    // a derived handle. Members inherit the root's persistence adapters and sendability unless `info` provides its own.
    template <class T>
    void RegisterHandleFamily(const std::string& family, HandleTypeInfo info = HandleTypeInfo()) {
        info.family = family;
        info.member.clear();
        RegisterHandleType<T>(family, std::move(info));
    }
    template <class T>
    void RegisterFamilyMember(const std::string& family, const std::string& member, const std::string& baseMember = std::string(), HandleTypeInfo info = HandleTypeInfo()) {
        static_assert(std::is_trivially_copyable_v<T> && sizeof(T) <= 8, "handle types must be trivially copyable and <= 8 bytes");
        if (const HandleTypeInfo* root = registry_.FindHandle(family)) {
            if (!info.toStable && !info.fromStable) { info.toStable = root->toStable; info.fromStable = root->fromStable; }
            if (!info.sendable) info.sendable = root->sendable;
        }
        info.name = family + "<" + member + ">";
        info.family = family;
        info.member = member;
        info.base = baseMember.empty() || baseMember == family ? family : family + "<" + baseMember + ">";
        info.cppKey = &detail::TypeKey<T>::tag;
        AddHandle(std::move(info));
    }
    // Host structs: a script struct `name` with these fields exists for native signatures (a script declaration of the same name and
    // fields, such as `struct vec3` in <math/vector>, is the same type). Fields must be listed in declaration order.
    //   engine.RegisterStruct<Vec3>("vec3", { Field("x", &Vec3::x), Field("y", &Vec3::y), Field("z", &Vec3::z) });
    template <class T>
    void RegisterStruct(const std::string& name, std::vector<StructFieldSpec<T>> fields) {
        static_assert(std::is_class_v<T> && std::is_default_constructible_v<T>, "a registered struct must be a default constructible class");
        auto layout = std::make_shared<detail::StructLayout<T>>();
        layout->name = name;
        StructTypeInfo info;
        info.name = name;
        info.cppKey = &detail::TypeKey<T>::tag;
        uint32_t off = 0;
        for (auto& f : fields) {
            info.fields.push_back({f.name, f.typeName(registry_)});
            f.install(*layout, off);
            off += f.slots;
        }
        layout->slots = off == 0 ? 1 : off;
        detail::StructReg<T>::layout = std::move(layout);
        AddStruct(std::move(info));
    }
    // Maps a host vector type onto the standard library's vector struct, so that natives taking and returning it work with the
    // functions and operators of <math/vector> (`Dot`, `Normalize`, `a + b`, ...). The members x, y[, z[, w]] must be public data
    // members of one scalar type (float -> vec2/3/4, double -> dvec2/3/4 of <math/dvector>, int32_t -> ivec2/3/4, uint32_t -> uvec2/3/4); this covers glm::vec3 (its
    // x / r / s union members included), glm::ivec2, DirectX::XMFLOAT3 and most game-side Vec3 structs. The script name is deduced
    // and returned; pass `name` to override it. Register before compiling.
    //   engine.RegisterVector<glm::vec3>();      engine.RegisterVector<glm::uvec2>();
    // Types that are not plain data members (double precision, accessor based) use RegisterStruct with FieldAccessor<float>(...).
    template <class T>
    std::string RegisterVector(std::string name = std::string()) {
        static_assert(detail::HasXY<T>, "RegisterVector needs public data members x and y");
        using S = detail::VecScalar<T>;
        static_assert(std::is_same_v<S, float> || std::is_same_v<S, double> || std::is_same_v<S, int32_t> || std::is_same_v<S, uint32_t>,
                      "RegisterVector supports float, double, int32_t and uint32_t components (use RegisterStruct + FieldAccessor to convert others)");
        constexpr int n = detail::HasXYZW<T> ? 4 : (detail::HasXYZ<T> ? 3 : 2);
        if (name.empty()) name = std::string(std::is_same_v<S, float> ? "vec" : (std::is_same_v<S, double> ? "dvec" : (std::is_same_v<S, int32_t> ? "ivec" : "uvec"))) + std::to_string(n);
        std::vector<StructFieldSpec<T>> f;
        f.push_back(Field("x", &T::x));
        f.push_back(Field("y", &T::y));
        if constexpr (detail::HasXYZ<T>) f.push_back(Field("z", &T::z));
        if constexpr (detail::HasXYZW<T>) f.push_back(Field("w", &T::w));
        RegisterStruct<T>(name, std::move(f));
        return name;
    }
    // Several vector types at once: engine.RegisterVectors<glm::vec2, glm::vec3, glm::vec4, glm::ivec3>();
    template <class... Ts> void RegisterVectors() { (RegisterVector<Ts>(), ...); }
    // A quaternion with float members x, y, z, w (glm::quat, DirectX::XMFLOAT4 used as one) becomes the library's `quat`.
    template <class T>
    void RegisterQuaternion(const std::string& name = "quat") {
        static_assert(detail::HasXYZW<T> && std::is_same_v<detail::VecScalar<T>, float>, "RegisterQuaternion needs float members x, y, z and w");
        RegisterStruct<T>(name, {Field("x", &T::x), Field("y", &T::y), Field("z", &T::z), Field("w", &T::w)});
    }
    // A square matrix type whose operator[](i) returns the i-th column vector (glm::mat3, glm::mat4) becomes <math/matrix>'s mat3 /
    // mat4: structs of columns c0..c3 (r0..r3 under MathConvention::MatrixLayout::RowVectors, where the same memory is read as rows).
    // The column type must be registered first (RegisterVector<glm::vec4>()), and the engine's math convention set before this call
    // (SetMathConvention), because the field names depend on it. glm is column-major with column vectors: the default convention.
    template <class T>
    void RegisterMatrix() {
        using Col = std::remove_cvref_t<decltype(std::declval<T&>()[0])>;
        static_assert(detail::HasXYZ<Col>, "RegisterMatrix needs a matrix whose operator[] returns a column vector with x, y, z[, w]");
        constexpr int n = detail::HasXYZW<Col> ? 4 : 3;
        static_assert(sizeof(T) == sizeof(Col) * static_cast<size_t>(n), "RegisterMatrix needs a square matrix (mat3 / mat4) without padding");
        const std::string prefix = mathConvention_.matrices == MathConvention::MatrixLayout::RowVectors ? "r" : "c";
        std::vector<StructFieldSpec<T>> f;
        for (int i = 0; i < n; ++i)
            f.push_back(FieldAccessor<Col, T>(prefix + std::to_string(i), [i](const T& m) { return m[i]; }, [i](T& m, const Col& v) { m[i] = v; }));
        RegisterStruct<T>("mat" + std::to_string(n), std::move(f));
    }
    // A square matrix without operator[] (DirectX::XMFLOAT4X4, a game's `float m[4][4]` / `_11` members, row-major storage) mapped onto
    // <math/matrix>'s mat3 / mat4 through an element accessor `float& elem(M& m, int row, int col)` (a generic lambda serves both
    // const and mutable access). `Col` is the registered host vector type of one row or column (RegisterVector<..>() first), N the
    // dimension. `rowsAreVectors` picks which index runs along a script vector: false -> script vector i is column i
    // (c0.. under the default convention), true -> it is row i (r0.. under MatrixLayout::RowVectors). A row-major host matrix that is
    // used with row vectors (DirectX) is `RegisterMatrixElements<M, Float4, 4>(elem, true)` under SetMathConvention(RowVectors).
    //   e.RegisterMatrixElements<XMF4x4, XMF4, 4>([](auto& m, int r, int c) -> auto& { return m.m[r][c]; }, true);
    template <class T, class Col, int N, class Elem>
    void RegisterMatrixElements(Elem elem, bool rowsAreVectors = false) {
        static_assert(N == 3 || N == 4, "RegisterMatrixElements supports 3x3 and 4x4 matrices");
        static_assert(detail::HasXYZ<Col> && (N == 3 || detail::HasXYZW<Col>), "the vector type needs x, y, z (and w for 4x4)");
        const std::string prefix = mathConvention_.matrices == MathConvention::MatrixLayout::RowVectors ? "r" : "c";
        auto get = [elem, rowsAreVectors](const T& m, int i) {
            Col v{};
            auto at = [&](int k) { return rowsAreVectors ? elem(m, i, k) : elem(m, k, i); };
            v.x = at(0);
            v.y = at(1);
            v.z = at(2);
            if constexpr (N == 4) v.w = at(3);
            return v;
        };
        auto set = [elem, rowsAreVectors](T& m, int i, const Col& v) {
            auto put = [&](int k, auto value) { (rowsAreVectors ? elem(m, i, k) : elem(m, k, i)) = value; };
            put(0, v.x);
            put(1, v.y);
            put(2, v.z);
            if constexpr (N == 4) put(3, v.w);
        };
        std::vector<StructFieldSpec<T>> f;
        for (int i = 0; i < N; ++i)
            f.push_back(FieldAccessor<Col, T>(prefix + std::to_string(i), [get, i](const T& m) { return get(m, i); },
                                              [set, i](T& m, const Col& v) { set(m, i, v); }));
        RegisterStruct<T>("mat" + std::to_string(N), std::move(f));
    }
    // Native enums, typed in signatures, usable in `switch` / `match`; snapshots store the enumerator name (see EnumTypeInfo).
    template <class E>
    void RegisterEnum(const std::string& name, std::vector<EnumValue> enumerators, EnumOptions options = EnumOptions()) {
        static_assert(std::is_enum_v<E>, "RegisterEnum needs an enum type");
        EnumTypeInfo info;
        info.name = name;
        info.underlying = detail::BuiltinTypeName<std::underlying_type_t<E>>();
        info.flags = options.flags;
        info.enumerators = std::move(enumerators);
        info.renames = std::move(options.renames);
        info.fallback = std::move(options.fallback);
        info.cppKey = &detail::TypeKey<E>::tag;
        AddEnum(std::move(info));
    }
    template <class T>
    void RegisterExternGlobal(const std::string& name, std::function<T()> getter, std::function<void(T)> setter = nullptr) {
        ExternGlobalInfo e;
        e.name = name;
        e.type = TypeNameOf<T>();
        e.read = [getter](NativeCall& c, Slot& out) { out = detail::ToSlot<T>(c, getter()); return true; };
        if (setter) e.write = [setter](NativeCall& c, Slot v) { setter(detail::FromSlot<T>(c, v)); return true; };
        AddExtern(std::move(e));
    }
    // The canonical script type name of a C++ type as the registry knows it.
    template <class T> std::string TypeNameOf() const { return detail::TypeNameOf<T>(registry_); }

    // --- registry manifest ------------------------------------------------------
    // The registered contract as JSON text: handle families and bases, structs, enums, natives (types, parameter names and defaults,
    // effects, async policy, callback signatures) and extern globals, with an explicit persistable flag per handle type. A tool can
    // import it into an Engine that has no host code (ImportManifest) and compile scripts against it; the registry signature of the
    // imported registry equals the live one, so modules compiled offline load in the real engine. Entries imported this way cannot
    // run (CreateInstance refuses a module that uses them). Standard library natives are not exported (every Engine registers them).
    std::string ExportManifest() const;
    bool ImportManifest(const std::string& json, std::string* error = nullptr);
    // A 32-digit hex fingerprint of everything in the registry that can change what a script compiles to: natives with parameter names,
    // defaults, effects, async data, handle families, structs, enums, externs. Stricter than the registry signature (which ignores
    // parameter names and defaults), independent of registration order, and equal for a live registry and the manifest imported from it.
    // Documentation and categories are not part of it. Native AOT modules are only used when it matches.
    std::string RegistryFingerprint() const;
    // Checks the host registrations (everything beyond the standard library) the way a call site would, without compiling a script:
    // parameter names (duplicates, more names than parameters), a required parameter after a defaulted one, defaults that do not parse
    // or do not type-check against their parameter, and signatures that do not resolve. Returns one message per problem; empty = fine.
    // Registration itself never fails on these (they used to surface at the first call site that used the native).
    std::vector<std::string> ValidateRegistry();

    // --- compilation and loading ---------------------------------------------
    CompileResult Compile(const SourceFile& root, const CompileOptions& options);
    std::shared_ptr<const Module> LoadModule(const uint8_t* data, size_t size, std::vector<Diagnostic>& errors);
    // Embedded standard library sources (<math>); the host resolver is consulted first.
    void AddBuiltinLibrary(const std::string& name, const std::string& source);

    // Chooses the coordinate / angle / matrix conventions of the standard math libraries and regenerates them. Call it before
    // compiling scripts (modules already compiled keep the convention they were compiled with). Returns false and leaves the
    // current convention in place when the axes are not an orthonormal frame.
    bool SetMathConvention(const MathConvention& convention, std::string* error = nullptr);
    const MathConvention& GetMathConvention() const { return mathConvention_; }

    // --- logging and Native AOT (rscript_aot.h) ---------------------------------
    // The engine reports problems that are not compile errors (a Native AOT module that is stale, a script that is not in the table)
    // through this callback; without one they are dropped.
    void SetLogCallback(LogCallback callback) { log_ = std::move(callback); }
    // nativeAotStrict: when a script is not served from a non-empty Native AOT table (no entry, or a stale one) the engine logs an
    // error and asserts, so a build that must ship AOT code cannot silently fall back to the compiler. Default false: it logs a
    // warning and compiles the script as usual.
    void SetNativeAotStrict(bool strict) { nativeAotStrict_ = strict; }
    bool NativeAotStrict() const { return nativeAotStrict_; }
    // Turns the Native AOT lookup in Compile off (the compiler is always used). Default true.
    void SetNativeAotEnabled(bool enabled) { nativeAotEnabled_ = enabled; }
    bool NativeAotEnabled() const { return nativeAotEnabled_; }

    // --- instances -------------------------------------------------------------
    std::unique_ptr<Instance> CreateInstance(std::shared_ptr<const Module> module, const InstanceDesc& desc,
                                             std::vector<std::string>* errors = nullptr);
    RestoreResult RestoreInstance(std::shared_ptr<const Module> module, const Snapshot& snapshot,
                                  const RestoreOptions& options);

    // Optional. Without a pool, `async safe` coroutine segments run inline on the owner thread.
    void SetThreadPool(IThreadPool* pool) { threadPool_ = pool; }
    IThreadPool* GetThreadPool() const { return threadPool_; }

    // A language service over `prelude` (see LanguageService). The compile options supply the include resolver and defines.
    std::unique_ptr<LanguageService> CreateLanguageService(const SourceFile& prelude, const CompileOptions& options = CompileOptions());

    MigrationRegistry& Migrations() { return migrations_; }
    const NativeRegistry& Registry() const { return registry_; }
    NativeRegistry& MutableRegistry() { return registry_; }

private:
    friend class Instance;
    template <auto Fn, class R, class... A>
    void AddStatic(const std::string& name, R (*fn)(A...), NativeInfo info, NativeDecl decl, bool method) {
        AddNative<false, R, A...>(name, reinterpret_cast<void (*)()>(fn), info, std::move(decl), method, &detail::DirectThunk<false, R, A...>::template InvokeStatic<Fn>);
    }
    template <auto Fn, class R, class... A>
    void AddStatic(const std::string& name, R (*fn)(NativeCall&, A...), NativeInfo info, NativeDecl decl, bool method) {
        AddNative<true, R, A...>(name, reinterpret_cast<void (*)()>(fn), info, std::move(decl), method, &detail::DirectThunk<true, R, A...>::template InvokeStatic<Fn>);
    }
    template <bool WithCall, class R, class... A>
    void AddNative(const std::string& name, void (*fn)(), NativeInfo info, NativeDecl decl, bool method,
                   decltype(&detail::DirectThunk<WithCall, R, A...>::Invoke) staticDirect = nullptr) {
        NativeFunction nf;
        nf.name = name;
        nf.info = info;
        if (info.pure) { nf.info.domain = ThreadDomain::Any; nf.info.effects = kFxNone; nf.info.deterministic = true; }
        nf.fn = fn;
        nf.thunk = &detail::Thunk<WithCall, R, A...>::Invoke;
        detail::SetDirect<WithCall, R, A...>(nf);
        if (nf.direct && !nf.exact && staticDirect) nf.direct = reinterpret_cast<void (*)()>(staticDirect);
        nf.retType = TypeNameOf<R>();
        (nf.paramTypes.push_back(TypeNameOf<std::decay_t<A>>()), ...);
        FinishNative(std::move(nf), std::move(decl), method);
    }
    void FinishNative(NativeFunction nf, NativeDecl decl = NativeDecl(), bool method = false);
    void AddHandle(HandleTypeInfo info);
    void AddExtern(ExternGlobalInfo info);
    void AddStruct(StructTypeInfo info);
    void AddEnum(EnumTypeInfo info);
    void RegisterStandardNatives();
    void RegisterStringNatives();   // src/rscript_stdlib_string.cpp: string members, ParseInt32 ... ParseBool

    void Log(LogSeverity severity, const std::string& message) const { if (log_) log_(severity, message); }
    LogCallback log_;
    bool nativeAotStrict_ = false;
    bool nativeAotEnabled_ = true;
    uint32_t configGeneration_ = 0;                  // bumped by AddBuiltinLibrary / SetMathConvention (part of the fingerprint cache key)
    mutable std::mutex fingerprintMutex_;            // Compile may run on several threads
    mutable std::string fingerprintCache_;
    mutable uint64_t fingerprintKey_ = 0;
    mutable std::set<std::string> aotWarned_;        // one warning per script and reason
    friend struct AotAccess;

    NativeRegistry registry_;
    struct BuiltinCounts { size_t natives = 0, handles = 0, externs = 0, structs = 0, enums = 0; } builtin_;   // registered by the constructor (not exported)
    MigrationRegistry migrations_;
    std::map<std::string, std::string> builtinLibs_;
    MathConvention mathConvention_;
    IThreadPool* threadPool_ = nullptr;
};

namespace detail {
template <class T> bool HostArgSlot(Instance& inst, const T& v, Slot& out) {
    if constexpr (IsStringLike<T>) return inst.InternString(std::string_view(v), out);
    else { static NativeCall none; out = ToSlot<T>(none, v); return true; }
}
template <class R> R HostResult(Instance& inst, Slot s) {
    if constexpr (std::is_same_v<R, std::string>) return inst.StringValue(s);
    else { static_assert(!std::is_same_v<R, std::string_view>, "return std::string, not std::string_view"); static NativeCall none; return FromSlot<R>(none, s); }
}
}  // namespace detail

template <class R, class... A> class Function<R(A...)> {
public:
    using Result = std::conditional_t<std::is_void_v<R>, bool, std::optional<R>>;
    Function() = default;
    Function(Instance* inst, FunctionHandle fn) : inst_(inst), fn_(fn) {}
    bool Valid() const { return inst_ != nullptr; }
    Result operator()(A... args) const {
        constexpr size_t N = sizeof...(A);
        Slot slots[N ? N : 1];
        size_t i = 0;
        bool ok = inst_ != nullptr && (detail::HostArgSlot<std::decay_t<A>>(*inst_, args, slots[i++]) && ...);
        Slot ret;
        ok = ok && inst_->InvokeSlots(fn_, slots, N, &ret);
        if constexpr (std::is_void_v<R>) return ok;
        else { if (!ok) return std::nullopt; return detail::HostResult<R>(*inst_, ret); }
    }
private:
    Instance* inst_ = nullptr;
    FunctionHandle fn_;
};

template <class Sig> Function<Sig> Instance::Bind(std::string_view name, std::string* error) {
    return BindImpl(static_cast<Sig*>(nullptr), name, error);
}

template <class R, class... A> Function<R(A...)> Instance::BindImpl(R (*)(A...), std::string_view name, std::string* error) {
    auto fail = [&](const std::string& why) { if (error) *error = why; return Function<R(A...)>(); };
    FunctionHandle h = Find(name);
    if (!h.Valid()) return fail("unknown or ambiguous function '" + std::string(name) + "' (overloads need the full stable id)");
    const FunctionInfo& f = module_->functions[static_cast<size_t>(h.index)];
    if (f.IsCoroutine()) return fail("'" + f.stableId + "' is a coroutine; start it with StartCoroutine");
    if (f.params.size() != sizeof...(A)) return fail("'" + f.stableId + "' takes " + std::to_string(f.params.size()) + " argument(s)");
    if (module_->types.Get(f.ret).kind == TypeKind::Struct) return fail("'" + f.stableId + "' returns a struct, which cannot be returned to the host yet");
    const std::string want[] = {engine_->template TypeNameOf<std::decay_t<A>>()..., std::string()};
    for (size_t i = 0; i < sizeof...(A); ++i)
        if (module_->types.Name(f.params[i]) != want[i])
            return fail("argument " + std::to_string(i + 1) + " of '" + f.stableId + "' is " + module_->types.Name(f.params[i]) + ", not " + want[i]);
    const std::string retWant = engine_->template TypeNameOf<R>();
    if (module_->types.Name(f.ret) != retWant) return fail("'" + f.stableId + "' returns " + module_->types.Name(f.ret) + ", not " + retWant);
    return Function<R(A...)>(this, h);
}

}  // namespace rscript

// ===========================================================================
// Implementation details shared by the rscript_*.cpp files.
// ===========================================================================
#ifdef RSCRIPT_INTERNAL
#define RSCRIPT_INTERNAL_INCLUDED 1

#include <string>

namespace rscript {
namespace detail {

// ---- source locations and diagnostics ------------------------------------
struct SourceLoc {
    uint32_t source = 0;
    uint32_t line = 0;
    uint32_t col = 0;
    uint32_t offset = 0;
    uint32_t expansion = 0;   // 0 = not produced by a macro expansion
};

struct ExpansionRecord {
    std::string macro;
    SourceLoc defLoc;
    SourceLoc useLoc;
    uint32_t parent = 0;
};

class DiagSink {
public:
    std::vector<std::string> files;
    std::vector<ExpansionRecord> expansions{ExpansionRecord()};   // index 0 unused
    std::vector<Diagnostic> diags;
    uint32_t errors = 0;

    uint32_t AddFile(const std::string& path);
    void Report(Severity sev, DiagCode code, const SourceLoc& loc, std::string message,
                std::vector<std::string> notes = {});
    void Error(DiagCode code, const SourceLoc& loc, std::string message, std::vector<std::string> notes = {}) {
        Report(Severity::Error, code, loc, std::move(message), std::move(notes));
    }
    void Warning(DiagCode code, const SourceLoc& loc, std::string message, std::vector<std::string> notes = {}) {
        Report(Severity::Warning, code, loc, std::move(message), std::move(notes));
    }
    bool HasErrors() const { return errors != 0; }
    std::string FileName(uint32_t id) const { return id < files.size() ? files[id] : std::string("<unknown>"); }
};

// ---- tokens ---------------------------------------------------------------
#define RSCRIPT_KEYWORDS(X)                                                                          \
    X(If, "if") X(Else, "else") X(While, "while") X(Do, "do") X(For, "for") X(Switch, "switch")      \
    X(Case, "case") X(Default, "default") X(Break, "break") X(Continue, "continue")                  \
    X(Return, "return") X(Spawn, "spawn") X(Await, "await") X(Sync, "sync") X(Race, "race")          \
    X(Rush, "rush") X(Branch, "branch") X(Defer, "defer") X(Checkpoint, "checkpoint")                \
    X(Global, "global") X(Transient, "transient") X(Extern, "extern") X(Const, "const")              \
    X(Coroutine, "coroutine") X(Async, "async") X(Safe, "safe") X(Pure, "pure")                      \
    X(Deterministic, "deterministic") X(Suspend, "suspend") X(Struct, "struct") X(Enum, "enum")      \
    X(Class, "class") X(Operator, "operator") X(Native, "native") X(True, "true") X(False, "false") X(Match, "match")        \
    X(Void, "void") X(Bool, "bool") X(Int8, "int8") X(Int16, "int16") X(Int32, "int32")              \
    X(Int64, "int64") X(UInt8, "uint8") X(UInt16, "uint16") X(UInt32, "uint32") X(UInt64, "uint64")  \
    X(Float, "float") X(Double, "double") X(String, "string")

enum class Tok : uint8_t {
    Eof, Ident, IntLit, FloatLit, StringLit, Pragma, Hash, HashHash,
    LParen, RParen, LBrace, RBrace, LBracket, RBracket, Semi, Comma, Dot, DotDot, Colon, Question,
    Plus, Minus, Star, Slash, Percent, Amp, Pipe, Caret, Tilde, Bang, Less, Greater, Assign,
    PlusAssign, MinusAssign, StarAssign, SlashAssign, PercentAssign, AmpAssign, PipeAssign, CaretAssign,
    ShlAssign, ShrAssign, EqEq, NotEq, FatArrow, LessEq, GreaterEq, AndAnd, OrOr, Shl, Shr, PlusPlus, MinusMinus,
#define RSCRIPT_X(name, text) Kw##name,
    RSCRIPT_KEYWORDS(RSCRIPT_X)
#undef RSCRIPT_X
    Count
};
const char* TokName(Tok t);   // spelling for diagnostics

enum LitFlags : uint8_t { kLitUnsigned = 1, kLitLong = 2, kLitF32 = 4, kLitF64 = 8, kLitNonDecimal = 16, kLitAngled = 32 };

struct Token {
    Tok kind = Tok::Eof;
    SourceLoc loc;
    uint32_t length = 0;
    bool bol = false;        // first token on its line
    bool space = false;      // preceded by whitespace
    std::string text;        // identifier / pragma name / decoded string contents
    uint64_t ival = 0;
    double fval = 0;
    float f32val = 0;
    uint8_t litFlags = 0;
};

void Lex(uint32_t sourceId, const std::string& text, DiagSink& sink, std::vector<Token>& out);
bool ParseFloatLiteral(const std::string& text, double& d, float& f);   // locale independent

// ---- preprocessor ---------------------------------------------------------
struct PPConfig {
    std::vector<std::pair<std::string, std::string>> defines;
    IIncludeResolver* resolver = nullptr;
    const std::map<std::string, std::string>* builtinLibs = nullptr;
    uint32_t maxIncludeDepth = 64;
    uint32_t maxMacroDepth = 64;
    uint64_t maxTokens = 4000000;
};
struct PPResult {
    std::vector<Token> tokens;       // ends with Eof
    std::vector<Dependency> deps;    // deterministic order of first inclusion
    std::vector<IncludeRecord> includes;   // every include answered by the host resolver, in request order
};
bool Preprocess(const SourceFile& root, const PPConfig& config, DiagSink& sink, PPResult& out);

// ---- AST --------------------------------------------------------------------
struct Expr;
struct TypeSyntax {
    SourceLoc loc;
    std::string name;
    std::vector<TypeSyntax> args;   // Task<T>
    bool isConst = false;
    bool isRef = false;
    bool isDynArray = false;
    std::vector<uint64_t> dims;     // fixed-size array dimensions written after the declarator name: name[2][3]
    std::vector<SourceLoc> dimLocs;
    std::vector<std::shared_ptr<Expr>> dimExprs;   // parallel to dims: null for an integer literal, else a constant expression (const globals, arithmetic); dims[i] is then unused
    bool valid = false;
};

enum class EK : uint8_t {
    IntLit, FloatLit, BoolLit, StringLit, Ident, Unary, Binary, Assign, Ternary, Call, Member, Cast, Spawn, Await, Index, InitList, Tuple, Group, Try, MatchExpr
};
enum class Ref : uint8_t { None, Local, Global, Extern, Function, Native, EnumValue, Builtin, TypeName, Field, StructCtor, ArrayLength, ArrayMethod, Variant, VariantGet, SpanMethod, Group, TaskCancel };

struct Expr;
using ExprP = std::unique_ptr<Expr>;

struct Expr {
    EK kind = EK::IntLit;
    SourceLoc loc;
    Tok op = Tok::Eof;               // Unary / Binary / Assign operator
    bool postfix = false;            // ++ / -- postfix
    bool isMethod = false;           // Call: receiver in `a`
    std::string name;                // identifier, member name, callee name
    std::string str;                 // string literal contents
    uint64_t ival = 0;
    double fval = 0;
    float f32val = 0;
    uint8_t litFlags = 0;
    bool bval = false;
    ExprP a, b, c;
    std::vector<ExprP> args;
    std::vector<std::string> argNames;     // Call: `name: value` arguments (DesignAdditions AL); empty, or parallel to args with "" for positional ones.
    std::vector<SourceLoc> argNameLocs;    // parallel to argNames; both are consumed (cleared) by the checker when the call is resolved
    std::vector<TypeSyntax> typeArgs;      // Call: explicit type arguments `F<Door>(...)` / `e.As<Door>()` (resolved to natives registered under the mangled name)
    std::vector<int32_t> locals;     // Group (sync / race): hidden locals holding the task handles, then the collected values
    TypeSyntax castType;
    std::unique_ptr<struct Stmt> match;   // MatchExpr: an SK::Match whose arms each hold one SK::Yield
    // --- filled by semantic analysis ---
    TypeId type = tid::Error;
    Ref ref = Ref::None;
    int32_t index = -1;              // local register / global / function / native / enumerator index
    int64_t constValue = 0;          // folded integer constant (enum values, literals)
    bool isPoly = false;             // untyped literal awaiting a target type
    bool polyBranches = false;       // Ternary: both branches are untyped numeric literals that were given a common type; Coerce may re-target them (DesignAdditions AT)
    bool implicitCast = false;       // Cast inserted by the compiler
    TypeId castFrom = tid::Error;
    int32_t builtin = 0;             // 1 = WaitSeconds, 2 = WaitFrames
    int32_t awaitKind = 0;           // Await: 1 timer, 2 frames, 3 task value, 4 call
    uint32_t resumeIndex = 0;
};

struct Param { TypeSyntax type; std::string name; SourceLoc loc; ExprP defaultValue; };   // defaultValue: `T x = <constant>` (function parameters only)
struct Stmt;
using StmtP = std::unique_ptr<Stmt>;
// ForEach (`for (T x : seq)` / `for (I i, T x : seq)`) only exists between the parser and semantic analysis: the checker lowers it
// into a plain For (hidden counter, element copy per iteration), so code generation never sees it (DesignAdditions AB).
enum class SK : uint8_t { Block, VarDecl, ExprStmt, If, While, DoWhile, For, Switch, Break, Continue, Return, Defer, Checkpoint, Match, Unpack, Yield, Empty, ForEach };

// `match` arm pattern over Option / Result: None, Some(x), Ok(x), Ok(), Error(e). `x` binds the payload.
struct VariantPat {
    SourceLoc loc;
    std::string name;                     // None / Some / Ok / Error
    std::string bind;                     // binding name, empty when absent or `_`
    bool hasParens = false;
    int32_t local = -1;                   // binding local (sema)
    bool tag = false;                     // value of the tag slot this pattern matches (Some / Ok = true)
    uint32_t payloadSlot = 0;             // first slot of the bound payload inside the matched value
};

struct SwitchCase {
    SourceLoc loc;
    bool isDefault = false;
    std::vector<VariantPat> pats;         // match over Option/Result
    std::vector<ExprP> labels;            // empty for default; a section may stack several labels
    std::vector<StmtP> body;
    std::vector<int64_t> values;          // folded case label constants (filled by sema)
    std::vector<std::string> strValues;   // case labels of a switch over a string (filled by sema)
};

struct Stmt {
    SK kind = SK::Empty;
    SourceLoc loc;
    std::vector<StmtP> body;              // Block / Defer body
    ExprP expr;                           // ExprStmt / Return / VarDecl initialiser / conditions
    StmtP init, thenS, elseS, step;       // If / loops (step is an ExprStmt)
    ExprP stepExpr;
    ExprP rangeHi;                        // ForEach: `for (T i : lo..hi)` integer range (expr = lo, rangeHi = hi, exclusive)
    std::vector<SwitchCase> cases;
    std::vector<Param> unpack;         // Unpack: `(T a, U b) = expr;` targets (name `_` discards)
    std::vector<int32_t> unpackLocals;    // Unpack: local per target (-1 for `_`), filled by sema
    std::string name;                     // VarDecl name / Checkpoint label / ForEach element variable
    TypeSyntax declType;                  // VarDecl type / ForEach element type
    SourceLoc nameLoc;                    // ForEach: location of the element variable
    bool hasIndex = false;                // ForEach: `for (I i, T x : seq)` also declares an index variable
    TypeSyntax idxType;                   // ForEach index variable type, name and location
    std::string idxName;
    SourceLoc idxLoc;
    bool isConst = false;
    bool unassigned = false;              // VarDecl without initializer: starts unassigned, tracked by definite-assignment analysis (DesignAdditions AU)
    bool exprChecked = false;             // VarDecl: `expr` was already checked by the checker (used by `auto` integer range loops)
    uint8_t pragma = 0;                   // 1 vectorize, 2 novectorize (preserved for the vectorizer)
    // --- semantic annotations ---
    TypeId type = tid::Error;
    int32_t local = -1;
    uint32_t cleanupIndex = 0;
    std::string checkpointFor;            // label attached to the next suspension point
};

struct AttributeSyntax { std::string name; std::vector<ExprP> args; SourceLoc loc; };

struct FunctionDecl {
    SourceLoc loc;
    bool pure = false, deterministic = false, coroutine = false, async = false, safe = false, suspend = false;
    TypeSyntax ret;
    std::string name;
    std::vector<Param> params;
    StmtP body;                           // null for a forward declaration
};
struct GlobalDecl {
    SourceLoc loc;
    std::vector<AttributeSyntax> attrs;
    bool transient = false, isExtern = false, isConst = false;
    TypeSyntax type;
    std::string name;
    ExprP init;
};
struct EnumMemberSyntax { std::string name; ExprP value; SourceLoc loc; };
struct EnumDecl {
    SourceLoc loc;
    std::string name;
    TypeSyntax underlying;
    bool flags = false;
    std::vector<EnumMemberSyntax> members;
};
struct NativeStructDecl { SourceLoc loc; std::string name; };

struct StructFieldDecl { SourceLoc loc; TypeSyntax type; std::string name; };
struct StructDecl {
    SourceLoc loc;
    std::string name;
    std::vector<StructFieldDecl> fields;
};

struct Unit {
    std::vector<std::unique_ptr<EnumDecl>> enums;
    std::vector<std::unique_ptr<GlobalDecl>> globals;
    std::vector<std::unique_ptr<FunctionDecl>> functions;
    std::vector<std::unique_ptr<NativeStructDecl>> natives;
    std::vector<std::unique_ptr<StructDecl>> structs;
};

bool Parse(std::vector<Token>& tokens, DiagSink& sink, Unit& out);
// Parses one expression from text (native parameter defaults); null and diagnostics in `sink` on a syntax error.
ExprP ParseExpressionText(const std::string& text, DiagSink& sink);
// Parses one type from text (language service); false and diagnostics in `sink` on a syntax error.
bool ParseTypeText(const std::string& text, TypeSyntax& out, DiagSink& sink);

// ---- semantic analysis ------------------------------------------------------
struct CallEdge { int32_t callee = -1; SourceLoc loc; };
struct LocalSym {
    std::string name;
    TypeId type = tid::Error;
    bool isConst = false;
    bool isParam = false;
    bool rangeVar = false;    // loop variable of `for (T i : lo..hi)` (only changes diagnostics)
    bool loopVar = false;     // element / index variable of `for (T x : seq)`: read-only copy (only changes diagnostics)
    uint8_t refKind = 0;      // parameters: 0 by value, 1 `const T&`, 2 `T&`
    uint32_t shadow = 0;      // k-th local of this name in the function (stable frame-field identity)
};

struct FuncSym {
    std::string name;
    FunctionDecl* decl = nullptr;
    std::vector<TypeId> params;
    std::vector<uint8_t> paramRef;         // per parameter: 0 by value, 1 `const T&`, 2 `T&`
    std::vector<Param*> defaultSrc;        // per parameter: the declaration's default value (null when none); owned by the FunctionDecl
    std::vector<std::shared_ptr<const Expr>> defaults;   // per parameter: checked default (already converted to the parameter type), cloned into every call that omits it
    size_t minArgs = 0;                    // number of parameters without a default (they are always a prefix)
    TypeId ret = tid::Void;
    uint32_t flags = 0;
    std::string stableId;
    bool defined = false;
    std::set<int32_t> gwrites;             // globals written (directly, then transitively): used for reference aliasing checks
    std::vector<LocalSym> locals;          // params first
    // direct effect summary, propagated over the call graph by the effects pass
    bool readsGlobals = false, writesGlobals = false, usesExtern = false;
    bool callsUnsafeNative = false, callsImpureNative = false, callsNondetNative = false, spawns = false;
    std::vector<CallEdge> callees;
    std::vector<CallEdge> spawnees;
    SourceLoc firstGlobalUse, firstUnsafeCall, firstImpureCall, firstNondetCall, firstSpawn;
    std::string unsafeWhy, impureWhy, nondetWhy;
};

struct GlobalSym {
    GlobalDecl* decl = nullptr;
    std::string name;
    TypeId type = tid::Error;
    uint32_t flags = 0;
    uint32_t slot = 0;
    std::string category, tooltip;
    bool hasRange = false;
    double rangeMin = 0, rangeMax = 0;
};

struct SemaOut {
    TypeTable types;
    std::vector<FuncSym> funcs;
    std::vector<GlobalSym> globals;
    std::vector<NativeRef> natives;
    std::vector<const NativeFunction*> nativeFns;   // parallel to natives
    std::vector<ExternRef> externs;
    uint32_t numGlobalSlots = 0;
    std::unordered_map<std::string, int32_t> nativeIndex;   // signature -> index in natives
};

bool Analyze(Unit& unit, const NativeRegistry& registry, DiagSink& sink, SemaOut& out);

// ---- language service session (rscript_sema.cpp; used by LanguageService) -------------------------------------------------
// An analysed prelude that answers questions through the checker itself. A snippet is one expression checked inside a scratch
// function whose locals have the given (canonical) types; the type "null" means the literal.
struct LsSnippet {
    std::string text;
    std::vector<std::pair<std::string, std::string>> locals;   // name, type
};
struct LsSnippetResult {
    bool ok = false;
    std::string type, error;
    std::vector<std::string> notes;
    int32_t funcIndex = -1;                  // script function chosen by a call
    const NativeFunction* native = nullptr;  // native chosen by a call
    std::vector<std::string> argTypes;       // after conversion (defaults and the receiver included)
    bool async = false, coroutine = false;
};
class SemaSession {
public:
    SemaSession(Unit&& unit, const NativeRegistry& registry, DiagSink& sink);
    ~SemaSession();
    bool Ok() const;
    const Unit& GetUnit() const;
    const SemaOut& Out() const;
    bool Canonical(const std::string& text, std::string& canonical, std::string& error);
    bool Convertible(const std::string& from, const std::string& to, std::string& why);
    LsSnippetResult Check(const LsSnippet& snippet);
    // Natives left out of every lookup because one of their types is not registered: (name, reason).
    std::vector<std::pair<std::string, std::string>> ExcludedNatives() const;
    struct Impl;
private:
    std::unique_ptr<Impl> impl_;
};

// ---- code generation --------------------------------------------------------
bool GenerateModule(Unit& unit, SemaOut& sema, const CompileOptions& options, const PPResult& pp,
                    DiagSink& sink, Module& out);

// ---- bytecode optimizer (rscript_opt.cpp) ---------------------------------------------
// Rewrites the code of a freshly generated module (before verification). Coroutines and functions with defer are left alone.
void OptimizeModule(Module& module, int optLevel);

// Static description of an opcode's operand fields (shared by the verifier and the optimizer).
enum class ImmKind : uint8_t { None, Imm32, Jump, Const, Str, Global, Extern, Func, Native, Cleanup, CvtPair };
struct OpDesc {
    uint8_t regs = 0;      // bit0: a, bit1: b, bit2: c are registers
    ImmKind imm = ImmKind::None;
    bool valid = true;
};
OpDesc Describe(uint16_t op);

// ---- runtime structures (VM, scheduler, snapshots) ------------------------------------
struct Frame {
    uint32_t func = 0;
    uint32_t pc = 0;      // while the frame is not on top: the return address
    uint32_t base = 0;    // index of the frame's register 0 in ExecContext::stack
};
struct DeferRec { uint32_t frame = 0; uint32_t cleanup = 0; };
struct SuspendInfo {
    WaitKind kind = WaitKind::None;
    double amount = 0;        // seconds or frames
    TaskId awaited = 0;
    uint32_t resume = 0;      // resume point index
};

using ::rscript::RunStatus;   // defined with the public types (native AOT bodies return it too)

// Everything the interpreter needs to execute one logical thread of script. Used for synchronous
// calls (a temporary context) and for coroutine tasks (stored inside the task).
struct ExecContext {
    std::vector<Slot> stack;
    std::vector<Frame> frames;
    std::vector<DeferRec> defers;
    std::vector<uint32_t> cleanupRet;
    int64_t fuel = 0;          // remaining budget ticks
    uint32_t nativeDepth = 0;  // Native AOT functions currently active on the C++ stack (bounded: see kMaxNativeDepth in rscript_aot_rt.h)
    // Native AOT functions call each other without frames; a context started by one (aot::CallOut) counts the calls below it here.
    uint32_t depthBias = 0;
    std::vector<Fault> secondary;   // faults of cleanups that already ran in such a context (reported with the primary fault)
    Slot ret;
    Fault fault;
    TaskId taskId = 0;         // 0 for synchronous calls
    SuspendInfo susp;
};

// One dynamic-array buffer of the instance heap. A handle is kArrayTag | gen << 32 | (index + 1); handle 0 is the empty array.
constexpr uint32_t kMaxConcatOperands = 64;     // most strings one Op::ConcatN joins (code generator cap and verifier limit)
// The immediate of ArrAdd / ArrResize / ArrReserve / ArrAlgo: slots per element | element TypeId << 16 (0 = unknown: plain slots) | kArrNoStrings.
constexpr int32_t kArrNoStrings = 0x40000000;
constexpr int32_t kArrStrideMask = 0xFFFF;
constexpr int32_t kArrTypeShift = 16, kArrTypeMask = 0x3FFF;
inline TypeId ArrElemType(int32_t imm) { return static_cast<TypeId>((imm >> kArrTypeShift) & kArrTypeMask); }
inline const ArrayLayout* ArrLayoutOf(const Module& m, TypeId elem) {   // null: plain slots
    return elem < m.arrayLayouts_.size() && m.arrayLayouts_[elem].stride != 0 && m.arrayLayouts_[elem].width < 8 ? &m.arrayLayouts_[elem] : nullptr;
}
// Sub-operations of Op::ArrAlgo (operand c, low byte). Argument registers start at b; IndexOf / Contains write their result to R[b].
enum ArrAlgoOp : uint16_t {
    kAlgoInsert = 1,       // R[b] = index in [0, length], R[b + 1 ..] = the element
    kAlgoSwapRemove = 2,   // R[b] = index: the last element takes its place, the array shrinks by one
    kAlgoReverse = 3,
    kAlgoSwap = 4,         // R[b], R[b + 1] = two indices
    kAlgoIndexOf = 5,      // R[b] = value -> R[b] = first index or -1 (single-slot elements)
    kAlgoContains = 6,     // R[b] = value -> R[b] = bool
    kAlgoSort = 7,         // ascending, stable (single-slot elements)
    kAlgoRemoveRange = 8,  // R[b] = start, R[b + 1] = count
    kAlgoAddRange = 9,     // R[b .. b + 2] = a span (handle, first, length) over elements of the same stride: appended in order
    kAlgoRemove = 10,      // R[b] = value -> R[b] = bool: the first equal element is removed, order kept (single-slot elements)
    // Map<K, V> (a dynamic array of entries {key, value} kept sorted by key; the key kind is the kind operand, key = single slot)
    kAlgoMapGet = 11,      // R[b] = key -> R[b] = entry index; faults KeyNotFound when absent
    kAlgoMapSet = 12,      // R[b .. b + stride - 1] = the entry (key, value slots): replaces the value of an existing key, else inserts in key order
    kAlgoMapRemove = 13,   // R[b] = key -> R[b] = bool: the entry is removed when present
    kAlgoMapHas = 14,      // R[b] = key -> R[b] = bool
    kAlgoMapTryGet = 15,   // R[b] = key -> R[b .. b + stride - 1] = an Option<V>: [has][value slots], zeros when absent
    kAlgoSum = 16,         // R[b] = the sum of the elements (integers widen to 64 bits, floats keep their width)
    kAlgoMin = 17,         // R[b] = the smallest element; faults on an empty array; a float NaN propagates
    kAlgoMax = 18,
    kAlgoLast = 18
};
// Element kinds for IndexOf / Contains / Sort (operand c, high byte).
enum ArrKind : uint16_t { kKindBits = 0, kKindSigned = 1, kKindF32 = 2, kKindF64 = 3, kKindString = 4 };
// One dynamic array: `length` elements of `stride` slots, each slot `width` bytes wide.
struct ArrayBuf {
    bool noStrings = false;        // elements can never hold a dynamic-string handle: the string collector skips the buffer
    bool live = false;
    bool mark = false;
    uint32_t stride = 1;
    uint32_t width = 8;
    uint32_t gen = 1;
    size_t length = 0;             // elements
    size_t capacity = 0;           // elements there is room for
    const ArrayLayout* layout = nullptr;   // not null when width < 8
    std::unique_ptr<uint64_t[]> mem;
    size_t words = 0;              // size of `mem`

    size_t Slots() const { return length * stride; }
    size_t ElemBytes() const { return static_cast<size_t>(stride) * width; }
    unsigned char* Bytes() { return reinterpret_cast<unsigned char*>(mem.get()); }
    const unsigned char* Bytes() const { return reinterpret_cast<const unsigned char*>(mem.get()); }
    unsigned char* Elem(size_t i) { return Bytes() + i * ElemBytes(); }
    const unsigned char* Elem(size_t i) const { return Bytes() + i * ElemBytes(); }
    // One slot of element i.
    Slot Get(size_t i, uint32_t field) const {
        if (width == 8) return reinterpret_cast<const Slot*>(mem.get())[i * stride + field];
        const bool sign = layout->isSigned[field] != 0;
        const unsigned char* p = Elem(i) + static_cast<size_t>(field) * width;
        if (width == 1) return sign ? Slot::FromI(static_cast<signed char>(*p)) : Slot::FromU(*p);
        uint32_t v;
        std::memcpy(&v, p, 4);
        return sign ? Slot::FromI(static_cast<int32_t>(v)) : Slot::FromU(v);
    }
    void Set(size_t i, uint32_t field, Slot v) {
        if (width == 8) { reinterpret_cast<Slot*>(mem.get())[i * stride + field] = v; return; }
        unsigned char* p = Elem(i) + static_cast<size_t>(field) * width;
        if (width == 1) { *p = static_cast<unsigned char>(v.bits); return; }
        const uint32_t x = static_cast<uint32_t>(v.bits);
        std::memcpy(p, &x, 4);
    }
    // An empty buffer for elements of this shape; memory is kept.
    void Shape(uint32_t slotsPerElement, const ArrayLayout* packed) {
        stride = slotsPerElement;
        layout = packed;
        width = packed ? packed->width : 8;
        length = 0;
        capacity = words * 8 / ElemBytes();
    }
    void Reserve(size_t elements) {
        if (elements <= capacity) return;
        const size_t need = (elements * ElemBytes() + 7) / 8;
        auto grown = std::make_unique_for_overwrite<uint64_t[]>(need);
        if (length) std::memcpy(grown.get(), mem.get(), length * ElemBytes());
        mem = std::move(grown);
        words = need;
        capacity = words * 8 / ElemBytes();
    }
    void Resize(size_t elements) {   // new elements are zero
        if (elements > capacity) Reserve(std::max(elements, std::max<size_t>(capacity * 2, 4)));
        if (elements > length) std::memset(Elem(length), 0, (elements - length) * ElemBytes());
        length = elements;
    }
    void Erase(size_t first, size_t count) {
        if (first + count < length) std::memmove(Elem(first), Elem(first + count), (length - first - count) * ElemBytes());
        length -= count;
    }
    void Free() { mem.reset(); words = 0; capacity = 0; length = 0; }
    // Arrays built by host code start as plain slots; compiled code that knows the element type packs them when it first sees them.
    void Pack(const ArrayLayout& to) {
        ArrayBuf n;
        n.Shape(stride, &to);
        n.Reserve(length);
        n.length = length;
        for (size_t i = 0; i < length; ++i) for (uint32_t f = 0; f < stride; ++f) n.Set(i, f, Get(i, f));
        mem = std::move(n.mem);
        words = n.words;
        width = n.width;
        layout = &to;
        capacity = n.capacity;
    }
};
// Copies n elements between arrays of one element type (which may be the same array, overlapping).
inline void CopyElems(ArrayBuf& to, size_t at, const ArrayBuf& from, size_t first, size_t n) {
    if (n == 0) return;
    if (to.width == from.width) { std::memmove(to.Elem(at), from.Elem(first), n * to.ElemBytes()); return; }
    for (size_t i = 0; i < n; ++i) for (uint32_t f = 0; f < to.stride; ++f) to.Set(at + i, f, from.Get(first + i, f));
}
constexpr uint64_t kArrayTag = 1ull << 62;

// Task::func of a native async operation (a task without script code).
constexpr uint32_t kNativeTaskFunc = 0xFFFFFFFFu;

struct Task {
    TaskId id = 0, parent = 0;
    uint32_t func = 0;
    TaskState state = TaskState::Queued;
    ExecContext ctx;
    uint32_t resume = 0;                 // resume point index while waiting / ready
    WaitKind wait = WaitKind::None;
    double due = 0;                      // timer: absolute time on the instance's timer clock; frames: absolute frame count
    uint32_t liveIndex = 0;              // position in TaskTable::Live()
    TaskId awaited = 0;
    uint64_t seq = 0;
    bool hasPending = false;
    Slot pending;
    std::string pendingFault;
    FaultKind pendingFaultKind = FaultKind::None;
    Slot result;
    bool hasResult = false;
    Fault fault;
    std::vector<TaskId> children;
    std::vector<TaskId> waiters;
    bool cancelRequested = false;
    bool isSafe = false;
    bool autoRelease = false;            // created by `await F()`: nobody holds its handle, so it is dropped once finished
    std::vector<Slot> resultRest, pendingRest;   // slots 1.. of a multi-slot result (struct / tuple / Option / Result); slot 0 is result / pending
    int32_t nativeIdx = -1;              // >= 0: a native async operation (func is kNativeTaskFunc); index into Impl::natives
    std::vector<ScriptValue> request;    // native operation: the arguments it was started with
    RunStatus outcome = RunStatus::Completed;   // result of a parallel segment

    // Back to the state of a fresh task, keeping the capacity of the vectors (tasks are recycled).
    void Reset() {
        id = 0; parent = 0; func = 0;
        state = TaskState::Queued;
        ctx.defers.clear(); ctx.cleanupRet.clear();
        ctx.fuel = 0; ctx.ret = Slot(); ctx.taskId = 0; ctx.susp = SuspendInfo();
        if (ctx.fault.kind != FaultKind::None || !ctx.fault.message.empty()) ctx.fault = Fault();
        resume = 0; wait = WaitKind::None; due = 0; awaited = 0; seq = 0;
        hasPending = false; pending = Slot(); pendingFault.clear(); pendingFaultKind = FaultKind::None;
        result = Slot(); hasResult = false;
        if (fault.kind != FaultKind::None || !fault.message.empty()) fault = Fault();
        children.clear(); waiters.clear();
        cancelRequested = false; isSafe = false; autoRelease = false; outcome = RunStatus::Completed;
        nativeIdx = -1; request.clear(); resultRest.clear(); pendingRest.clear();
    }
};

// All tasks of an instance: id -> task in O(1) (open addressing, no per-task node), dense iteration, recycled Task objects.
class TaskTable {
public:
    Task* Find(TaskId id) const {
        if (slots_.empty()) return nullptr;
        const size_t mask = slots_.size() - 1;
        for (size_t i = Hash(id) & mask;; i = (i + 1) & mask) {
            const Entry& e = slots_[i];
            if (e.idx == 0) return nullptr;
            if (e.id == id) return live_[e.idx - 1].get();
        }
    }
    // A fresh (reset) task registered under `id`; it stays valid until erased.
    Task* Create(TaskId id) {
        std::unique_ptr<Task> t;
        if (!pool_.empty()) { t = std::move(pool_.back()); pool_.pop_back(); t->Reset(); }
        else t = std::make_unique<Task>();
        t->id = id;
        return Insert(std::move(t));
    }
    // Registers a task built elsewhere (snapshot restore).
    Task* Adopt(std::unique_ptr<Task> t) { return Insert(std::move(t)); }
    void Erase(TaskId id) {
        if (slots_.empty()) return;
        const size_t mask = slots_.size() - 1;
        size_t i = Hash(id) & mask;
        for (;; i = (i + 1) & mask) {
            if (slots_[i].idx == 0) return;
            if (slots_[i].id == id) break;
        }
        const uint32_t liveIdx = slots_[i].idx - 1;
        // backward-shift deletion keeps probe sequences intact without tombstones
        size_t j = i;
        for (;;) {
            j = (j + 1) & mask;
            if (slots_[j].idx == 0) break;
            const size_t k = Hash(slots_[j].id) & mask;
            if ((j > i && (k <= i || k > j)) || (j < i && (k <= i && k > j))) { slots_[i] = slots_[j]; i = j; }
        }
        slots_[i].idx = 0;
        // swap-remove from the dense list
        std::unique_ptr<Task> dead = std::move(live_[liveIdx]);
        if (liveIdx + 1 != live_.size()) {
            live_[liveIdx] = std::move(live_.back());
            live_[liveIdx]->liveIndex = liveIdx;
            SetIdx(live_[liveIdx]->id, liveIdx + 1);
        }
        live_.pop_back();
        --count_;
        if (pool_.size() < 4096) {
            if (dead->ctx.stack.capacity() > 4096) std::vector<Slot>().swap(dead->ctx.stack);
            pool_.push_back(std::move(dead));
        }
    }
    void Clear() { slots_.clear(); live_.clear(); count_ = 0; }
    size_t Size() const { return count_; }
    bool Empty() const { return count_ == 0; }
    // Dense list of all tasks, in no particular order.
    const std::vector<std::unique_ptr<Task>>& Live() const { return live_; }
    std::vector<Task*> Sorted() const {
        std::vector<Task*> v;
        v.reserve(live_.size());
        for (const auto& t : live_) v.push_back(t.get());
        std::sort(v.begin(), v.end(), [](const Task* a, const Task* b) { return a->id < b->id; });
        return v;
    }

private:
    struct Entry { TaskId id = 0; uint32_t idx = 0; };   // idx = live index + 1; 0 = empty
    static size_t Hash(TaskId id) { return static_cast<size_t>((id * 0x9E3779B97F4A7C15ull) >> 20); }
    Task* Insert(std::unique_ptr<Task> t) {
        if ((count_ + 1) * 2 > slots_.size()) Grow();
        t->liveIndex = static_cast<uint32_t>(live_.size());
        const TaskId id = t->id;
        Task* raw = t.get();
        live_.push_back(std::move(t));
        const size_t mask = slots_.size() - 1;
        size_t i = Hash(id) & mask;
        while (slots_[i].idx != 0) i = (i + 1) & mask;
        slots_[i].id = id;
        slots_[i].idx = static_cast<uint32_t>(live_.size());
        ++count_;
        return raw;
    }
    void SetIdx(TaskId id, uint32_t idx) {
        const size_t mask = slots_.size() - 1;
        for (size_t i = Hash(id) & mask;; i = (i + 1) & mask) if (slots_[i].idx != 0 && slots_[i].id == id) { slots_[i].idx = idx; return; }
    }
    void Grow() {
        const size_t n = slots_.empty() ? 64 : slots_.size() * 2;
        slots_.assign(n, Entry());
        const size_t mask = n - 1;
        for (size_t li = 0; li < live_.size(); ++li) {
            size_t i = Hash(live_[li]->id) & mask;
            while (slots_[i].idx != 0) i = (i + 1) & mask;
            slots_[i].id = live_[li]->id;
            slots_[i].idx = static_cast<uint32_t>(li + 1);
        }
    }
    std::vector<Entry> slots_;
    std::vector<std::unique_ptr<Task>> live_;
    std::vector<std::unique_ptr<Task>> pool_;
    size_t count_ = 0;
};

// A task waiting on the timer clock or the frame clock (min-heap entry; stale entries are dropped lazily).
struct TimerEntry {
    double due = 0;
    uint64_t seq = 0;
    TaskId id = 0;
};
struct TimerLater {
    bool operator()(const TimerEntry& a, const TimerEntry& b) const { return a.due > b.due || (a.due == b.due && a.seq > b.seq); }
};

// Scratch state of native code that runs (see RunContext): what a NativeCall and the fault paths need.
struct NativeScratch {
    NativeCall call;
    FaultKind fkind = FaultKind::None;
    std::string fmsg, err, joined;
};

}  // namespace detail

struct Instance::Impl {
    Instance* self = nullptr;
    const Module* module = nullptr;
    void* owner = nullptr;                               // host owner context for natives
    InstanceLimits limits;
    std::vector<const NativeFunction*> natives;          // bound, parallel to Module::natives
    struct AsyncSig { std::vector<TypeId> params; TypeId ret = tid::Void; };
    std::vector<AsyncSig> asyncSigs;                     // parallel to `natives`; only filled for async natives
    std::vector<const ExternGlobalInfo*> externs;        // bound, parallel to Module::externs
    std::vector<Slot> globals;
    std::vector<std::string> dynStrings;
    std::vector<detail::ArrayBuf> arrays;                // dynamic-array heap
    std::vector<uint32_t> freeArrays;
    size_t arraySlotsLive = 0;
    uint32_t arrayAllocsSinceGc = 0;
    size_t arrayGcThreshold = 4096;
    bool gcInhibit = false;                              // set while a restore holds unrooted arrays
    std::vector<detail::ExecContext*> activeCtx;         // contexts executing on the owner thread (GC roots)
    std::vector<uint8_t> strState;                       // per dynamic string: 0 free, 1 live, 2 marked (during a collection)
    std::vector<uint32_t> freeStrings;
    detail::StrTable dynIndex;                           // text -> index into dynStrings
    size_t dynBytes = 0;
    size_t strLive = 0;
    size_t strGcThreshold = 1024;
    size_t strBytesThreshold = 1u << 20;
    bool strGcWanted = false;                            // set by Intern; the VM collects at its next safe point
    detail::TaskTable tasks;
    std::vector<TaskId> ready;
    // scheduler: timers and frame waits live in min-heaps, so a sleeping task costs nothing per pump
    double timerClock = 0;                               // sum of the pump deltas
    double frameClock = 0;                               // number of pumps
    std::vector<detail::TimerEntry> timerHeap, frameHeap;
    std::vector<detail::TimerEntry> frameNext, scratchFrame;   // WaitFrames(1): due at the next pump, already in registration order
    std::vector<TaskId> scratchRound;                    // per-pump scratch (capacity is kept)
    std::vector<detail::Task*> scratchSafe, scratchOwner, scratchWoken;
    double RemainingOf(const detail::Task& t) const { return t.state == TaskState::WaitingFrames ? t.due - frameClock : t.due - timerClock; }
    void RebuildTimers();                                // after a snapshot restore
    detail::NativeScratch nativeScratch;                 // Native AOT: for the outermost native function running on the owner thread
    bool nativeScratchBusy = false;
    std::deque<TaskId> finishedRoot;
    TaskId nextTaskId = 1;
    uint64_t nextSeq = 1;
    uint32_t activeTasks = 0;     // non-terminal tasks (the maxTasks limit applies to these)
    bool inPump = false;
    uint64_t pumpTicks = 0;
    int32_t onStart = -1, onUpdate = -1, onStop = -1, onAfterRestore = -1;   // optional lifecycle functions

    static constexpr uint64_t kDynStringBit = 1ull << 63;   // a string handle: an index into dynStrings with this bit set, else a literal of the module
    std::string_view Str(Slot s) const {
        const uint64_t h = s.bits;
        if (h & kDynStringBit) { const uint64_t i = h & ~kDynStringBit; return i < dynStrings.size() ? std::string_view(dynStrings[static_cast<size_t>(i)]) : std::string_view(); }
        return h < module->strings.size() ? std::string_view(module->strings[static_cast<size_t>(h)]) : std::string_view();
    }
    // The handle of a text. One text has one handle (a literal of the module is found as that literal), so equal strings have equal handles.
    bool Intern(std::string_view s, Slot& out);
    bool uniqueStrings = false;                          // ... provided the module lists no literal twice (the compiler does not)
    bool StrEqual(Slot a, Slot b) const { return a.bits == b.bits || (!uniqueStrings && Str(a) == Str(b)); }
    bool CreateTask(uint32_t func, const Slot* args, TaskId parent, TaskId& out, std::string& err, bool autoRelease = false);
    // Starts the native async operation `nativeIdx` with the arguments in registers `args` (owner thread).
    bool StartNativeOp(int32_t nativeIdx, const Slot* args, TaskId parent, TaskId& out, std::string& err, bool autoRelease);
    std::vector<TaskId> releaseQueue;                    // finished autoRelease tasks, dropped at the end of the pump
    void ReleaseFinished();
    // Cancels every pending native operation whose policy is CancelOnSave (called by a save once nothing else blocks it).
    void CancelNativeOpsForSave(Instance& inst);
    detail::Task* FindTask(TaskId id);
    // Dynamic-array heap (owner thread only).
    // nullptr for the empty array / an invalid handle (inline: this is the decode on every array access)
    detail::ArrayBuf* ArrGet(Slot h) {
        const uint64_t v = h.bits;
        const uint64_t idx = v & 0xFFFFFFFFull;   // index + 1; 0 wraps to a huge value below
        if ((v >> 62) != 1 || idx - 1 >= arrays.size()) return nullptr;
        detail::ArrayBuf& b = arrays[static_cast<size_t>(idx - 1)];
        if (!b.live || b.gen != static_cast<uint32_t>((v >> 32) & 0x3FFFFFFFull)) return nullptr;
        return &b;
    }
    bool ArrValid(Slot h) const { return h.bits == 0 || ArrIndex(h) != SIZE_MAX; }
    size_t ArrIndex(Slot h) const;                                     // SIZE_MAX when invalid
    // A new zeroed array of `length` elements. `layout` (null: plain slots) must outlive it: it belongs to the module.
    bool ArrAlloc(uint32_t stride, size_t length, Slot& out, std::string& err, bool noStrings = false, const detail::ArrayLayout* layout = nullptr);
    bool ArrGrow(detail::ArrayBuf& b, size_t newLength, std::string& err);       // account for + resize (zero fill)
    void ReleaseArray(size_t index);                                   // free one buffer immediately
    void CollectArrays();
    // Dynamic strings are reclaimed by a conservative mark-and-sweep (globals, register files, task slots, array contents).
    void CollectStrings();
};

namespace detail {

// Controlled access to Instance internals for the runtime / snapshot translation units.
struct InstanceAccess {
    static Instance* Create() { return new Instance(); }
    static std::shared_ptr<const Module>& ModuleRef(Instance& i) { return i.module_; }
    static Engine*& EngineRef(Instance& i) { return i.engine_; }
    static InstanceDesc& Desc(Instance& i) { return i.desc_; }
    static std::unique_ptr<Instance::Impl>& ImplRef(Instance& i) { return i.impl_; }
    static std::function<void(const Fault&)>& Handler(Instance& i) { return i.faultHandler_; }
    static std::vector<Fault>& FaultList(Instance& i) { return i.faults_; }
    static uint64_t& Ticks(Instance& i) { return i.ticks_; }
    static double& SimTime(Instance& i) { return i.simTime_; }
    static bool& Stopped(Instance& i) { return i.stopped_; }
    static bool& Started(Instance& i) { return i.hasStarted_; }
    static std::vector<std::shared_ptr<SaveTicket>>& Tickets(Instance& i) { return i.tickets_; }
    static Engine& GetEngine(Instance& i) { return *i.engine_; }
};

// VM entry points (rscript_vm.cpp)
bool ArrAlgoExec(Instance::Impl& im, Slot* R, const Instr& in, FaultKind& fkind, std::string& fmsg);   // Op::ArrAlgo on the registers at R
void LocationOf(const Module& m, uint32_t pc, std::string& file, uint32_t& line, uint32_t& col);
bool PrepareCall(Instance& inst, ExecContext& ctx, uint32_t func, const Slot* args, size_t nargs);

// An ExecContext borrowed for one synchronous call; nested calls borrow further ones. Every thread keeps a few and all instances share them: a call
// allocates nothing, and a host that updates thousands of instances one after the other keeps using the same warm memory. The state is whatever the
// last call left, except for taskId: PrepareCall resets the rest.
class ContextLease {
public:
    ContextLease();
    ~ContextLease();
    ContextLease(const ContextLease&) = delete;
    ContextLease& operator=(const ContextLease&) = delete;
    ExecContext& operator*() const { return *c_; }
    ExecContext* operator->() const { return c_; }

private:
    ExecContext* c_;
};
// Runs the top frame of `ctx` until the frame stack is down to `stopDepth` frames (0 = until the whole thread of script ends).
RunStatus RunContext(Instance& inst, ExecContext& ctx, bool worker, uint32_t stopDepth = 0);
void UnwindDefers(Instance& inst, ExecContext& ctx, std::vector<Fault>* secondary);
void CancelTaskById(Instance& inst, TaskId id);   // cancels a task (and its children), running its cleanups
Fault MakeFault(const Module& m, const ExecContext& ctx, FaultKind kind, const std::string& msg, uint32_t pc);
// Conversions between host values and slots (rscript_runtime.cpp)
bool ValueToSlot(Instance::Impl& im, TypeId t, const ScriptValue& v, Slot& out, std::string& err, bool intern);
// Multi-slot (struct / tuple / Option) forms: `out` / `s` hold types.Slots(t) slots.
bool ValueToSlots(Instance::Impl& im, TypeId t, const ScriptValue& v, Slot* out, std::string& err, bool intern);
bool SlotsToValue(const Instance::Impl& im, TypeId t, const Slot* s, ScriptValue& out);
bool SlotToValue(const Instance::Impl& im, TypeId t, Slot s, ScriptValue& out);
bool CanConvertValue(const Module& m, TypeId t, const ScriptValue& v);

// ---- portable checked arithmetic (return true on overflow) --------------------------
inline bool AddOv64(int64_t a, int64_t b, int64_t& r) {
    if ((b > 0 && a > std::numeric_limits<int64_t>::max() - b) || (b < 0 && a < std::numeric_limits<int64_t>::min() - b)) return true;
    r = a + b; return false;
}
inline bool SubOv64(int64_t a, int64_t b, int64_t& r) {
    if ((b < 0 && a > std::numeric_limits<int64_t>::max() + b) || (b > 0 && a < std::numeric_limits<int64_t>::min() + b)) return true;
    r = a - b; return false;
}
inline bool MulOv64(int64_t a, int64_t b, int64_t& r) {
    const int64_t mx = std::numeric_limits<int64_t>::max(), mn = std::numeric_limits<int64_t>::min();
    if (a == 0 || b == 0) { r = 0; return false; }
    if ((a == -1 && b == mn) || (b == -1 && a == mn)) return true;
    if (a > 0) { if (b > 0 ? a > mx / b : b < mn / a) return true; }
    else { if (b > 0 ? a < mn / b : b < mx / a) return true; }
    r = a * b; return false;
}
inline bool AddOvU64(uint64_t a, uint64_t b, uint64_t& r) { r = a + b; return r < a; }
inline bool SubOvU64(uint64_t a, uint64_t b, uint64_t& r) { if (a < b) return true; r = a - b; return false; }
inline bool MulOvU64(uint64_t a, uint64_t b, uint64_t& r) {
    if (a != 0 && b > std::numeric_limits<uint64_t>::max() / a) return true;
    r = a * b; return false;
}

// ---- helpers ----------------------------------------------------------------
// The text ToString gives a number, written to `buf` (kNumberChars characters are enough); returns its length.
constexpr size_t kNumberChars = 64;
size_t FormatInt(char* buf, int64_t v);
size_t FormatUInt(char* buf, uint64_t v);
size_t FormatReal(char* buf, double v);   // like printf("%.9g"), independent of the locale
std::string FormatFloat(double v);
std::string CanonicalSignature(const std::string& name, const std::vector<std::string>& params, const std::string& ret);
bool IsValidUtf8(const std::string& s);

}  // namespace detail
}  // namespace rscript

#endif  // RSCRIPT_INTERNAL

#endif  // RSCRIPT_H_INCLUDED
