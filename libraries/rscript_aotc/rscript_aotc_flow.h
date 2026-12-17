// rscript_aotc_flow.h - Native AOT generator: what the bytecode of a function computes, in terms C++ can express. Internal to aotc/.
//
// Bytecode works on numbered 64-bit registers that are reused for unrelated values. C++ compilers are good at typed local variables and bad at
// one big array that everything aliases, so the generator first turns registers into variables:
//
//   * a WEB is one variable: the definitions and uses of a register that can reach each other. Each web gets one C++ type, inferred from the
//     operations that define it (or, for values of unknown origin, from the ones that use it);
//   * registers that are indexed at run time (fixed-size local arrays) are a REGION of memory instead: a C++ array, or slots of the script stack;
//   * a VIEW is a decoded dynamic-array handle (element pointer, length). Views are loaded before a loop when nothing inside can change them;
//   * a web needs a HOME on the script stack when it may hold a string or array handle while something can run a garbage collection: the
//     collectors scan that stack, not C++ variables.
#pragma once

#ifndef RSCRIPT_INTERNAL
#define RSCRIPT_INTERNAL
#endif
#include "../rscript.h"
#include "rscript_aotc.h"

#include <cstdint>
#include <string>
#include <vector>

namespace rscript::aot::gen {

// The C++ type of a value. The numeric kinds have the numbers of rscript::tid. Raw: 64 bits that are never a string or array (entity handles,
// task ids, string literals). Ref: 64 bits that may be a string or array handle.
enum class Ty : uint8_t { None = 0, Bool = 1, I8, I16, I32, I64, U8, U16, U32, U64, F32, F64, Raw, Ref };
inline bool IsFloat(Ty t) { return t == Ty::F32 || t == Ty::F64; }
inline bool IsSigned(Ty t) { return t >= Ty::I8 && t <= Ty::I64; }
inline bool IsInt(Ty t) { return t >= Ty::I8 && t <= Ty::U64; }
Ty JoinTy(Ty a, Ty b);                             // the type that holds both without losing bits
Ty TyOf(const TypeTable& types, TypeId t);         // of a one-slot script type
struct Leaf;
std::vector<Leaf> SlotLeaves(const TypeTable& types, TypeId t);   // one per slot of a script type

struct Leaf { Ty ty = Ty::None; TypeId type = 0; };   // one slot of a signature; `type` 0 = unknown

// What a host function means for the code around a call to it.
struct NativeSig {
    bool known = false;          // the argument and result slots are known
    std::vector<Leaf> args, rets;
    bool collects = true;        // may run a garbage collection (it can call back into the script, or it creates strings or arrays)
    bool mutates = true;         // may change script arrays or globals
    bool owner = true;           // owner thread only
    bool newRefs = false;        // returns a string or array
    std::string lib;             // the engine's own math: the inline function in aot::lib
    bool toString = false;       // the engine's own ToString
};
struct FuncSig {
    std::vector<Leaf> params, rets;
    uint32_t declaredRets = 0;   // the rest of `rets` are by-reference parameters handed back
    bool native = false;         // gets a C++ body
    bool direct = false;         // ... that other generated functions call like a C++ function
    bool collects = true, mutates = true, owner = true;
};
struct ModuleInfo {
    const Module& m;
    std::vector<Leaf> globals;       // per global slot
    std::vector<NativeSig> natives;
    std::vector<FuncSig> funcs;
    std::vector<TypeId> arrayOf;     // per type: the dynamic array type with these elements, or 0
    explicit ModuleInfo(const Module& module, const NativeRegistry* registry);
    bool MayCollect(const Instr& in) const;   // may run a garbage collection
    bool MayMutate(const Instr& in) const;    // may change array buffers, or which array a global holds
    bool OwnerOnly(const Instr& in) const;    // needs the owner thread
};

struct Rng { uint32_t reg = 0, n = 0; };
struct Opnd { uint32_t reg = 0; int32_t web = -1; };   // web -1: the register is in a memory region
struct Node {
    Instr in;                        // one scalar operation (MovN, VAdd ... are split into their lanes)
    uint32_t pc = 0;                 // the instruction it comes from
    std::vector<Opnd> use, def;      // in operand order; an in/out operand is in both
    int32_t view = -1;               // the view this array access goes through
    bool loadView = false;           // ... which has to be loaded right before it
    std::vector<int32_t> save;       // await: webs the rest of the coroutine needs (stored to their homes first)
    const Opnd* UseOf(uint32_t reg) const { for (const Opnd& o : use) if (o.reg == reg) return &o; return nullptr; }
    const Opnd* DefOf(uint32_t reg) const { for (const Opnd& o : def) if (o.reg == reg) return &o; return nullptr; }
};
struct Web {
    uint32_t reg = 0;
    Ty ty = Ty::None;
    TypeId type = 0;                 // script type when known (array element types follow from it)
    bool param = false;
    bool init = false;               // may be read before it is written on some path: starts as zero
    bool home = false;
    bool text = false;               // a number that stands for its ToString text (see Flow::FuseText)
    std::string name;
};
struct Block {
    uint32_t first = 0, last = 0;    // nodes [first, last)
    std::vector<uint32_t> succ, pred;
    bool falls = false;              // control can continue with the next block in order
    int32_t resume = -1;             // index of the resume point that starts here
    std::vector<int32_t> liveIn;     // webs
    std::vector<int32_t> liveOut;
    std::vector<int32_t> hoist;      // loop header: views loaded when the loop is entered
    std::vector<char> loop;          // loop header with `hoist`: which blocks belong to the loop
};
struct Region {
    uint32_t first = 0, count = 0;
    bool onStack = false;            // slots of the script stack (may hold handles, or is too big, or must survive a suspension)
    Ty ty = Ty::None;                // a C++ array of this type; None: of slots
};
struct ViewKey {
    bool global = false;             // of the array in global slot `id`; otherwise of the handle in web `id`
    uint32_t id = 0;
    uint32_t stride = 0;             // slots per element; 0: length and indices count slots
    TypeId elem = 0;                 // element type
    bool operator==(const ViewKey& o) const { return global == o.global && id == o.id && stride == o.stride && elem == o.elem; }
};

// One function, analysed. `retTypes` of the other functions are read from `mi`, so Analyze may run several times while they are refined.
class Flow {
public:
    Flow(const ModuleInfo& mi, uint32_t function) : mi_(mi), m_(mi.m), fi_(mi.m.functions[function]), self_(mi.funcs[function]) {}
    void Analyze();

    std::vector<Node> nodes;
    std::vector<Block> blocks;       // in code order; unreachable code is dropped
    std::vector<Web> webs;
    std::vector<Region> regions;
    std::vector<ViewKey> views;
    std::vector<int32_t> rootOf;     // by web: the web whose handle it holds (itself, unless it is a plain copy); filled when there are views
    std::vector<Ty> memTy;           // per register in a region
    std::vector<int32_t> regionOf;   // per register, -1 = not in memory
    std::vector<int32_t> blockAt;    // per instruction of the function (pc - codeStart): the block it starts, or -1
    std::vector<int32_t> paramWeb;   // per parameter slot: its web, or -1 when it is unused or in memory
    bool needsFrame = false;         // keeps something on the script stack
    std::vector<Ty> returned;        // the joined type of every returned slot

    Ty OpndTy(const Opnd& o) const { return o.web >= 0 ? webs[static_cast<size_t>(o.web)].ty : memTy[o.reg]; }
    TypeId OpndType(const Opnd& o) const { return o.web >= 0 ? webs[static_cast<size_t>(o.web)].type : 0; }
    TypeId ElemType(const Opnd& array) const;                    // the element type of an array operand, 0 = unknown
    // Which registers an indexed access (LdRA, LdIdx ...) can touch: first, first + step, ... (count of them).
    struct Span { uint32_t first = 0, step = 1, count = 0; bool checked = false; };   // checked: the index was range-checked already
    Span Indexed(size_t node) const { return spans_[node]; }

private:
    void BuildNodes();
    void FindRegions();
    void Effects(const Node& n, std::vector<Rng>& use, std::vector<Rng>& def) const;
    void BuildBlocks();
    void BuildWebs();
    void InferTypes();
    void FuseText();
    void PlaceViews();
    void PlaceHomes();
    bool Offset(size_t node, uint32_t reg, uint64_t& max, uint64_t& stride, int depth) const;

    const ModuleInfo& mi_;
    const Module& m_;
    const FunctionInfo& fi_;
    const FuncSig& self_;
    std::vector<uint32_t> nodeAt_;   // first node of an instruction
    std::vector<char> leader_;       // per node
    std::vector<Span> spans_;        // per node
};

// Operation families: Add_I8 .. Add_F64 are ten opcodes in the order of Ty.
inline bool InFamily(uint16_t op, Op first, Ty& kind) {
    const uint16_t b = static_cast<uint16_t>(first);
    if (op < b || op >= b + kNumericKinds) return false;
    kind = static_cast<Ty>(static_cast<uint16_t>(Ty::I8) + (op - b));
    return true;
}
bool IsJump(uint16_t op);
bool IsAwait(Op op);
bool IsTerminator(Op op);            // control never continues with the next instruction (jumps: Jmp only)
inline int32_t CompareConst(const Instr& i) { return static_cast<int32_t>(static_cast<uint32_t>(i.b) | (static_cast<uint32_t>(i.c) << 16)); }

}  // namespace rscript::aot::gen

namespace rscript::aot::detail {
struct EmittedBody { uint32_t function; std::string symbol; bool onWorkers; };
// The typed C++ of a module's functions (rscript_aotc_emit.cpp); `bodies` receives the entry symbol of every function that has one.
std::string EmitNativeFunctions(const GenerateInput& in, const std::string& symbolPrefix, std::vector<EmittedBody>& bodies, GenerateStats& stats);
}  // namespace rscript::aot::detail
