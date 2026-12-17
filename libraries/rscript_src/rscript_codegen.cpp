// rscript_codegen.cpp - AST -> register bytecode (plan phases 7-9).
//
// Register model: parameters occupy registers 0..n-1, then (for non-void functions) one reserved return
// register, then locals and temporaries in stack order. A call places its arguments in consecutive
// registers at the top of the caller's frame; the callee's frame starts at the first argument register,
// so no argument copying happens and the result lands in the first argument register.
#ifndef RSCRIPT_INTERNAL
#define RSCRIPT_INTERNAL
#endif
#include "../rscript.h"

namespace rscript {
namespace detail {

namespace {

struct Label {
    int32_t pos = -1;
    std::vector<uint32_t> uses;
};

class ModuleGen {
public:
    ModuleGen(Unit& u, SemaOut& s, const CompileOptions& o, const PPResult& pp, DiagSink& d, Module& m)
        : unit_(u), sema_(s), opt_(o), pp_(pp), sink_(d), m_(m) {}

    bool Run() {
        uint32_t before = sink_.errors;
        m_.moduleId = opt_.moduleId;
        StrConst("");   // string 0 is always the empty string, so an all-zero slot is a valid empty string / empty array
        m_.scriptStateVersion = opt_.scriptStateVersion;
        m_.types = sema_.types;
        m_.natives = sema_.natives;
        m_.externs = sema_.externs;
        m_.numGlobalSlots = sema_.numGlobalSlots;
        m_.files = sink_.files;
        m_.dependencies = pp_.deps;
        for (const auto& g : sema_.globals) {
            // A struct global is exposed to the host and to snapshots as one global per scalar leaf ("pos.x").
            std::vector<StructLeaf> leaves;
            if (g.type != tid::Error && !(g.flags & kGlobalExtern) && m_.types.IsAggregate(g.type)) m_.types.Leaves(g.type, leaves);
            else { StructLeaf l; l.type = g.type; l.slot = 0; leaves.push_back(std::move(l)); }
            for (const auto& leaf : leaves) {
                GlobalInfo gi;
                gi.name = LeafId(g.name, leaf.path);
                gi.stableId = gi.name;
                gi.type = leaf.type;
                gi.flags = g.flags;
                gi.slot = g.slot + leaf.slot;
                gi.category = g.category;
                gi.tooltip = g.tooltip;
                gi.hasRange = g.hasRange;
                gi.rangeMin = g.rangeMin;
                gi.rangeMax = g.rangeMax;
                m_.globals.push_back(std::move(gi));
            }
        }
        for (size_t i = 0; i < sema_.funcs.size(); ++i) {
            GenFunction(sema_.funcs[i]);
            if (sink_.errors != before) return false;
        }
        GenInit();
        m_.BuildIndex();
        return sink_.errors == before;
    }

private:
    Unit& unit_;
    SemaOut& sema_;
    const CompileOptions& opt_;
    const PPResult& pp_;
    DiagSink& sink_;
    Module& m_;

    std::unordered_map<std::string, int32_t> stringIndex_;
    std::unordered_map<uint64_t, int32_t> constIndex_;

    struct Scope {
        enum Kind { Block, Loop, Switch } kind = Block;
        uint16_t regMark = 0;
        std::vector<int32_t> locals;
        uint32_t defers = 0;
        Label* brk = nullptr;
        Label* cont = nullptr;
    };

    // per-function state
    const FuncSym* fs_ = nullptr;
    FunctionInfo fi_;
    std::vector<Scope> scopes_;
    std::vector<uint16_t> localReg_;
    uint32_t next_ = 0, max_ = 0;
    uint16_t retReg_ = 0;
    std::vector<uint16_t> yieldDst_;   // result registers of the match expressions being generated (innermost last)
    bool hasRetReg_ = false;
    uint32_t outTotal_ = 0;                 // slots of `T&` parameters handed back after the result
    std::vector<uint32_t> outOffs_;         // per parameter: offset inside the out area
    SourceLoc loc_;
    std::unordered_map<std::string, int> resumeCounters_;
    bool overflowReported_ = false;

    // ---- low-level emission ---------------------------------------------------------------------
    uint32_t Emit(Op op, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0, int32_t imm = 0) {
        Instr in;
        in.op = static_cast<uint16_t>(op);
        in.a = static_cast<uint16_t>(a);
        in.b = static_cast<uint16_t>(b);
        in.c = static_cast<uint16_t>(c);
        in.imm = imm;
        m_.code.push_back(in);
        m_.dbgFile.push_back(static_cast<uint16_t>(loc_.source));
        m_.dbgLine.push_back(loc_.line);
        m_.dbgCol.push_back(static_cast<uint16_t>(std::min<uint32_t>(loc_.col, 65535)));
        return static_cast<uint32_t>(m_.code.size() - 1);
    }
    uint32_t Pc() const { return static_cast<uint32_t>(m_.code.size()); }

    void Bind(Label& l) {
        l.pos = static_cast<int32_t>(m_.code.size());
        for (uint32_t u : l.uses) m_.code[u].imm = l.pos;
        l.uses.clear();
    }
    void Jump(Op op, uint32_t a, uint32_t b, Label& l) {
        uint32_t i = Emit(op, a, b, 0, l.pos);
        if (l.pos < 0) l.uses.push_back(i);
    }

    uint16_t Alloc(uint32_t n = 1) {
        uint32_t r = next_;
        next_ += n;
        if (next_ > max_) max_ = next_;
        if (next_ > 60000 && !overflowReported_) {
            overflowReported_ = true;
            sink_.Error(DiagCode::CodegenLimit, loc_, "function '" + fs_->name + "' needs too many registers");
        }
        return static_cast<uint16_t>(r);
    }
    void FreeTo(uint32_t mark) { next_ = mark; }

    // ---- multi-slot (struct) helpers ---------------------------------------------------------------------
    uint32_t Slots(TypeId t) const { return t < m_.types.types.size() ? m_.types.types[t].slots : 1u; }
    bool IsStructT(TypeId t) const { return TD(t).kind == TypeKind::Struct; }
    // Struct, fixed array or dynamic array: compared as a whole (leaf by leaf), never by a single fused compare-and-branch.
    bool IsAggregateT(TypeId t) const { const TypeKind k = TD(t).kind; return k == TypeKind::Struct || k == TypeKind::Array || k == TypeKind::DynArray; }
    void MovN(uint32_t d, uint32_t src, uint32_t n) {
        if (d == src) return;
        if (d < src) for (uint32_t i = 0; i < n; ++i) Emit(Op::Mov, d + i, src + i);
        else for (uint32_t i = n; i-- > 0;) Emit(Op::Mov, d + i, src + i);
    }
    uint16_t PlaceN(uint16_t r, int dst, uint32_t n) {
        if (dst >= 0 && r != static_cast<uint16_t>(dst)) { MovN(static_cast<uint32_t>(dst), r, n); return static_cast<uint16_t>(dst); }
        return r;
    }
    uint16_t TargetN(int dst, uint32_t n) { return dst >= 0 ? static_cast<uint16_t>(dst) : Alloc(n); }

    // A storage location named by an identifier / field chain: a register range of the frame or a slot range of
    // the instance's globals (offsets of nested fields are folded in; nothing is emitted).
    // `dyn` is a register holding a run-time slot offset (from array indexing) added to `index`, or -1.
    // Heap = element of a dynamic array: `arr` holds the handle; either `fused` is the raw index register (single-slot
    // elements) or `dyn` is the slot offset produced by ArrOff.
    struct LV { enum Kind { Reg, Global, Extern, Heap } kind = Reg; uint32_t index = 0; int dyn = -1; int arr = -1; int fused = -1; uint32_t stride = 1; int fidx = -1; uint32_t fcount = 0; };
    bool IsLvChain(const Expr& e) const {
        if (e.kind == EK::Index) return e.a && (m_.types.IsSpan(e.a->type) || IsLvChain(*e.a));   // a span element is a heap element
        if (e.kind == EK::Member) return e.ref == Ref::Field && e.a && IsLvChain(*e.a);
        return e.kind == EK::Ident && (e.ref == Ref::Local || e.ref == Ref::Global || e.ref == Ref::Extern);
    }
    // True when the chain contains an index that is not a compile-time constant.
    bool HasDynIndex(const Expr& e) const {
        if (e.kind == EK::Index) return TD(e.a->type).kind == TypeKind::DynArray || m_.types.IsSpan(e.a->type) || e.b->kind != EK::IntLit || HasDynIndex(*e.a);
        if (e.kind == EK::Member && e.a) return HasDynIndex(*e.a);
        return false;
    }
    // May emit code (index scaling / bounds checks) and allocate temporaries; callers free them with FreeTo.
    // The handle of a dynamic array without copying it (a borrow). Variables yield their register; anything else is a
    // freshly computed temporary.
    uint16_t GenArrRef(Expr& e) {
        if (e.kind == EK::Ident) {
            if (e.ref == Ref::Local) return localReg_[static_cast<size_t>(e.index)];
            uint16_t t = Alloc();
            Emit(Op::LoadG, t, 0, 0, static_cast<int32_t>(sema_.globals[static_cast<size_t>(e.index)].slot));
            return t;
        }
        return GenExpr(e, -1);
    }
    LV ResolveLv(Expr& e) {
        if (e.kind == EK::Index && m_.types.IsSpan(e.a->type)) {
            // element of a span: SpanIdx bounds-checks against the span and yields the index into the viewed array
            LV h;
            h.kind = LV::Heap;
            h.arr = GenArrRef(*e.a);
            h.stride = Slots(e.type);
            loc_ = e.loc;
            uint16_t idx = GenExpr(*e.b, -1);
            uint16_t ix = Alloc();
            Emit(Op::SpanIdx, ix, static_cast<uint32_t>(h.arr), idx);
            h.fused = ix;
            return h;
        }
        if (e.kind == EK::Index && TD(e.a->type).kind == TypeKind::DynArray) {
            LV h;
            h.kind = LV::Heap;
            h.arr = GenArrRef(*e.a);
            uint32_t stride = Slots(e.type);
            loc_ = e.loc;
            uint16_t idx = GenExpr(*e.b, -1);
            h.stride = stride;
            if (stride == 1 || stride <= 0xFFFFu) { h.fused = idx; return h; }   // element access is one fused op (ArrGet / ArrLdF / ArrLdN)
            uint16_t off = Alloc();
            Emit(Op::ArrOff, off, static_cast<uint32_t>(h.arr), idx, static_cast<int32_t>(stride));
            h.dyn = off;
            return h;
        }
        if (e.kind == EK::Index) {
            LV b = ResolveLv(*e.a);
            uint32_t stride = Slots(e.type);
            if (e.b->kind == EK::IntLit) { b.index += static_cast<uint32_t>(e.b->constValue) * stride; return b; }
            loc_ = e.loc;
            if (b.fidx >= 0) {                          // a pending fused index: materialise the slot offset
                uint16_t foff = Alloc();
                Emit(Op::IdxMul, foff, static_cast<uint32_t>(b.fidx), 1, static_cast<int32_t>(b.fcount));
                b.dyn = foff;
                b.fidx = -1;
            }
            if (b.kind == LV::Heap && b.fused >= 0) {   // slot offset of the element, as ArrOff would compute it
                uint16_t eoff = Alloc();
                Emit(Op::ArrOff, eoff, static_cast<uint32_t>(b.arr), static_cast<uint32_t>(b.fused), static_cast<int32_t>(b.stride));
                b.dyn = eoff;
                b.fused = -1;
            }
            uint16_t idx = GenExpr(*e.b, -1);
            if (stride == 1 && b.dyn < 0 && (b.kind == LV::Reg || b.kind == LV::Global) && TD(e.a->type).count <= 0xFFFFu &&
                (b.kind == LV::Global || b.index <= 0xFFFFu)) {
                b.fidx = idx;                            // one fused op (LdGA/StGA/LdRA/StRA) does the bounds check and the access
                b.fcount = TD(e.a->type).count;
                return b;
            }
            uint16_t off = Alloc();
            Emit(Op::IdxMul, off, idx, static_cast<uint16_t>(stride), static_cast<int32_t>(TD(e.a->type).count));
            if (b.dyn >= 0) Emit(Fam(Op::Add_I8, tid::U64), off, static_cast<uint32_t>(b.dyn), off);
            b.dyn = off;
            return b;
        }
        if (e.kind == EK::Member) {
            LV b = ResolveLv(*e.a);
            b.index += static_cast<uint32_t>(e.constValue);
            return b;
        }
        LV l;
        if (e.ref == Ref::Local) { l.kind = LV::Reg; l.index = localReg_[static_cast<size_t>(e.index)]; }
        else {
            l.kind = e.ref == Ref::Extern ? LV::Extern : LV::Global;
            l.index = sema_.globals[static_cast<size_t>(e.index)].slot;
        }
        return l;
    }
    // One-slot access through a resolved location; `k` is the slot offset inside the value being accessed.
    void EmitLoadLV(const LV& l, uint32_t dstReg, uint32_t k) {
        if (l.kind == LV::Heap) {
            if (l.fused >= 0 && l.stride == 1) Emit(Op::ArrGet, dstReg, static_cast<uint32_t>(l.arr), static_cast<uint16_t>(l.fused));
            else if (l.fused >= 0) Emit(Op::ArrLdF, dstReg, static_cast<uint32_t>(l.arr), static_cast<uint16_t>(l.fused), static_cast<int32_t>((l.stride << 16) | (l.index + k)));
            else Emit(Op::ArrLd, dstReg, static_cast<uint32_t>(l.arr), static_cast<uint16_t>(l.dyn), static_cast<int32_t>(l.index + k));
        } else if (l.fidx >= 0 && l.kind == LV::Global) {
            Emit(Op::LdGA, dstReg, l.fcount, static_cast<uint16_t>(l.fidx), static_cast<int32_t>(l.index + k));
        } else if (l.fidx >= 0 && l.kind == LV::Reg) {
            Emit(Op::LdRA, dstReg, l.index, static_cast<uint16_t>(l.fidx), static_cast<int32_t>((k << 16) | l.fcount));
        } else if (l.kind == LV::Reg) {
            if (l.dyn < 0) { if (dstReg != l.index + k) Emit(Op::Mov, dstReg, l.index + k); }
            else Emit(Op::LdIdx, dstReg, l.index, static_cast<uint16_t>(l.dyn), static_cast<int32_t>(k));
        } else if (l.dyn >= 0) Emit(Op::LdGIdx, dstReg, 0, static_cast<uint16_t>(l.dyn), static_cast<int32_t>(l.index + k));
        else Emit(l.kind == LV::Extern ? Op::LoadX : Op::LoadG, dstReg, 0, 0, static_cast<int32_t>(l.index + k));
    }
    void EmitStoreLV(const LV& l, uint32_t srcReg, uint32_t k) {
        if (l.kind == LV::Heap) {
            if (l.fused >= 0 && l.stride == 1) Emit(Op::ArrPut, srcReg, static_cast<uint32_t>(l.arr), static_cast<uint16_t>(l.fused));
            else if (l.fused >= 0) Emit(Op::ArrStF, srcReg, static_cast<uint32_t>(l.arr), static_cast<uint16_t>(l.fused), static_cast<int32_t>((l.stride << 16) | (l.index + k)));
            else Emit(Op::ArrSt, srcReg, static_cast<uint32_t>(l.arr), static_cast<uint16_t>(l.dyn), static_cast<int32_t>(l.index + k));
        } else if (l.fidx >= 0 && l.kind == LV::Global) {
            Emit(Op::StGA, srcReg, l.fcount, static_cast<uint16_t>(l.fidx), static_cast<int32_t>(l.index + k));
        } else if (l.fidx >= 0 && l.kind == LV::Reg) {
            Emit(Op::StRA, srcReg, l.index, static_cast<uint16_t>(l.fidx), static_cast<int32_t>((k << 16) | l.fcount));
        } else if (l.kind == LV::Reg) {
            if (l.dyn < 0) { if (srcReg != l.index + k) Emit(Op::Mov, l.index + k, srcReg); }
            else Emit(Op::StIdx, srcReg, l.index, static_cast<uint16_t>(l.dyn), static_cast<int32_t>(k));
        } else if (l.dyn >= 0) Emit(Op::StGIdx, srcReg, 0, static_cast<uint16_t>(l.dyn), static_cast<int32_t>(l.index + k));
        else Emit(l.kind == LV::Extern ? Op::StoreX : Op::StoreG, srcReg, 0, 0, static_cast<int32_t>(l.index + k));
    }
    // n consecutive slots starting at slot 0 of the accessed value; a whole array element is one op
    void EmitLoadLVRange(const LV& l, uint32_t dstReg, uint32_t n) {
        if (l.kind == LV::Heap && l.fused >= 0 && l.stride > 1 && l.index == 0 && n == l.stride) {
            Emit(Op::ArrLdN, dstReg, static_cast<uint32_t>(l.arr), static_cast<uint16_t>(l.fused), static_cast<int32_t>(n));
            return;
        }
        for (uint32_t i = 0; i < n; ++i) EmitLoadLV(l, dstReg + i, i);
    }
    void EmitStoreLVRange(const LV& l, uint32_t srcReg, uint32_t n) {
        if (l.kind == LV::Heap && l.fused >= 0 && l.stride > 1 && l.index == 0 && n == l.stride) {
            Emit(Op::ArrStN, srcReg, static_cast<uint32_t>(l.arr), static_cast<uint16_t>(l.fused), static_cast<int32_t>(n));
            return;
        }
        for (uint32_t i = 0; i < n; ++i) EmitStoreLV(l, srcReg + i, i);
    }
    void EmitZero(uint32_t reg, TypeId leafType) {
        if (leafType == tid::String) Emit(Op::LoadStr, reg, 0, 0, StrConst(""));
        else Emit(Op::LoadI, reg, 0, 0, 0);
    }

    int32_t StrConst(const std::string& s) {
        auto it = stringIndex_.find(s);
        if (it != stringIndex_.end()) return it->second;
        m_.strings.push_back(s);
        int32_t i = static_cast<int32_t>(m_.strings.size() - 1);
        stringIndex_[s] = i;
        return i;
    }
    int32_t Const64(uint64_t bits) {
        auto it = constIndex_.find(bits);
        if (it != constIndex_.end()) return it->second;
        m_.constants.push_back(bits);
        int32_t i = static_cast<int32_t>(m_.constants.size() - 1);
        constIndex_[bits] = i;
        return i;
    }
    void LoadBits(uint32_t dst, uint64_t bits, bool signedSmall) {
        int64_t sv = static_cast<int64_t>(bits);
        if (signedSmall && sv >= std::numeric_limits<int32_t>::min() && sv <= std::numeric_limits<int32_t>::max())
            Emit(Op::LoadI, dst, 0, 0, static_cast<int32_t>(sv));
        else if (!signedSmall && bits <= static_cast<uint64_t>(std::numeric_limits<int32_t>::max()))
            Emit(Op::LoadI, dst, 0, 0, static_cast<int32_t>(bits));
        else
            Emit(Op::LoadK, dst, 0, 0, Const64(bits));
    }

    // ---- type helpers ---------------------------------------------------------------------------------
    const TypeDesc& TD(TypeId t) const { return m_.types.Get(t); }
    // Numeric kind used to pick a specialised opcode. Enums use their underlying type; non-numeric slot
    // types (bool, handle, task) compare as 64-bit slots.
    TypeId OpType(TypeId t) const {
        const TypeDesc& d = TD(t);
        if (d.kind == TypeKind::Enum) return d.underlying;
        if (d.kind == TypeKind::Int || d.kind == TypeKind::UInt || d.kind == TypeKind::Float) return t;
        if (t == tid::IntLit) return tid::I32;
        if (t == tid::FloatLit) return tid::F32;
        return tid::I64;
    }
    bool IsFloatT(TypeId t) const { return TD(OpType(t)).kind == TypeKind::Float; }
    bool IsIntT(TypeId t) const { TypeKind k = TD(OpType(t)).kind; return k == TypeKind::Int || k == TypeKind::UInt; }
    bool IsSignedT(TypeId t) const { return TD(OpType(t)).kind == TypeKind::Int; }

    Op Fam(Op base, TypeId t) const { return NumericOp(base, OpType(t)); }

    // ---- functions -------------------------------------------------------------------------------------
    void BeginFunction(const FuncSym* fs) {
        fs_ = fs;
        fi_ = FunctionInfo();
        scopes_.clear();
        localReg_.assign(fs ? fs->locals.size() : 0, 0);
        next_ = 0;
        max_ = 0;
        resumeCounters_.clear();
        hasRetReg_ = false;
        retReg_ = 0;
        outTotal_ = 0;
        outOffs_.clear();
    }

    // Layout of the by-reference results of a call: [result][out of 1st `T&` param][out of 2nd] ...
    uint32_t OutLayout(const FuncSym& f, std::vector<uint32_t>& offs) const {
        uint32_t total = 0;
        offs.assign(f.params.size(), 0);
        for (size_t i = 0; i < f.params.size(); ++i) {
            if (i < f.paramRef.size() && f.paramRef[i] == 2) { offs[i] = total; total += Slots(f.params[i]); }
        }
        return total;
    }
    uint32_t ResultSlots(TypeId t) const { return t == tid::Void ? 0u : Slots(t); }
    void EmitOutCopies() {
        const uint32_t rn = ResultSlots(fs_->ret);
        for (size_t i = 0; i < fs_->params.size(); ++i)
            if (i < fs_->paramRef.size() && fs_->paramRef[i] == 2)
                MovN(static_cast<uint32_t>(retReg_) + rn + outOffs_[i], localReg_[i], Slots(fs_->params[i]));
    }
    void StoreToLvalue(Expr& lv, uint16_t src, uint32_t n) {
        uint32_t mark = next_;
        LV l = ResolveLv(lv);
        if (l.kind == LV::Reg && l.dyn < 0 && l.fidx < 0) MovN(l.index, src, n);
        else EmitStoreLVRange(l, src, n);
        FreeTo(mark);
    }

    void GenFunction(const FuncSym& fs) {
        BeginFunction(&fs);
        loc_ = fs.decl->loc;
        fi_.name = fs.name;
        fi_.stableId = fs.stableId;
        // Struct parameters are flattened into one entry per scalar leaf ("v.x"), so the VM, the host call path and
        // snapshots keep treating every parameter as a single slot.
        for (size_t i = 0; i < fs.params.size(); ++i) {
            fi_.declParams.push_back(fs.params[i]);
            fi_.declParamNames.push_back(fs.decl->params[i].name);
            std::vector<StructLeaf> leaves;
            m_.types.Leaves(fs.params[i], leaves);
            for (const auto& leaf : leaves) {
                fi_.params.push_back(leaf.type);
                fi_.paramNames.push_back(LeafId(fs.decl->params[i].name, leaf.path));
            }
        }
        fi_.ret = fs.ret;
        fi_.flags = fs.flags;
        outTotal_ = OutLayout(fs, outOffs_);
        fi_.outSlots = outTotal_;
        fi_.fileIndex = fs.decl->loc.source;
        fi_.codeStart = Pc();

        Scope fn;
        fn.kind = Scope::Block;
        for (size_t i = 0; i < fs.params.size(); ++i) {
            localReg_[i] = Alloc(Slots(fs.params[i]));
            fn.locals.push_back(static_cast<int32_t>(i));
        }
        if (ResultSlots(fs.ret) + outTotal_ > 0) { retReg_ = Alloc(ResultSlots(fs.ret) + outTotal_); hasRetReg_ = true; }
        fn.regMark = static_cast<uint16_t>(next_);
        scopes_.push_back(std::move(fn));

        for (auto& st : fs.decl->body->body) GenStmt(*st);

        loc_ = fs.decl->body->loc;
        if (fs.ret == tid::Void) {
            EmitDefers(0);
            if (outTotal_ > 0) {
                EmitOutCopies();
                Emit(Op::RetN, retReg_, outTotal_);
                Emit(Op::Trap, 0, 0, 0, StrConst("unreachable"));   // the verifier wants a terminator other than RetN last
            } else Emit(Op::RetV);
        } else {
            Emit(Op::Trap, 0, 0, 0, StrConst("function '" + fs.name + "' ended without returning a value"));
        }
        scopes_.pop_back();
        fi_.codeEnd = Pc();
        fi_.numRegs = std::max<uint32_t>(max_, 1);
        m_.functions.push_back(std::move(fi_));
    }

    void GenInit() {
        bool hasInit = false;
        for (const auto& g : sema_.globals) if (g.decl && g.decl->init && !(g.flags & kGlobalExtern)) hasInit = true;
        if (!hasInit) return;
        BeginFunction(nullptr);
        FuncSym dummy;
        dummy.name = "$init";
        fs_ = &dummy;
        fi_.name = "$init";
        fi_.stableId = "$init()->void";
        fi_.flags = kFnInternal;
        fi_.codeStart = Pc();
        Scope fn;
        scopes_.push_back(fn);
        bool any = false;
        for (const auto& g : sema_.globals) {
            if (!g.decl || !g.decl->init || (g.flags & kGlobalExtern)) continue;
            any = true;
            loc_ = g.decl->init->loc;
            uint32_t mark = next_;
            uint16_t r = GenExpr(*g.decl->init, -1);
            for (uint32_t i = 0; i < Slots(g.type); ++i) Emit(Op::StoreG, r + i, 0, 0, static_cast<int32_t>(g.slot + i));
            FreeTo(mark);
        }
        Emit(Op::RetV);
        scopes_.pop_back();
        fi_.codeEnd = Pc();
        fi_.numRegs = std::max<uint32_t>(max_, 1);
        if (any) {
            m_.initFunction = static_cast<int32_t>(m_.functions.size());
            m_.functions.push_back(std::move(fi_));
        }
        fs_ = nullptr;
    }

    // ---- scopes and defers ------------------------------------------------------------------------------
    void PushScope(Scope::Kind k) {
        Scope s;
        s.kind = k;
        s.regMark = static_cast<uint16_t>(next_);
        scopes_.push_back(std::move(s));
    }
    void EmitDefers(size_t downToScope) {
        // Emits cleanup runs for every scope at index >= downToScope (innermost first), without popping.
        for (size_t i = scopes_.size(); i-- > downToScope;) {
            for (uint32_t k = 0; k < scopes_[i].defers; ++k) Emit(Op::DeferRun);
            EmitArrayFrees(scopes_[i]);
        }
    }
    // Dynamic arrays are owned by their variable: release the buffers of the scope array locals (parameters are
    // borrowed from the caller and never freed here). The runtime collector catches anything an abrupt exit skips.
    void EmitArrayFrees(const Scope& s) {
        for (int32_t id : s.locals) {
            const LocalSym& ls = fs_->locals[static_cast<size_t>(id)];
            if (!ls.isParam && TD(ls.type).kind == TypeKind::DynArray) Emit(Op::ArrFree, localReg_[static_cast<size_t>(id)]);
        }
    }
    void PopScope() {
        Scope& s = scopes_.back();
        for (uint32_t k = 0; k < s.defers; ++k) Emit(Op::DeferRun);
        EmitArrayFrees(s);
        next_ = s.regMark;
        scopes_.pop_back();
    }
    size_t FindScope(bool loopOnly) const {
        for (size_t i = scopes_.size(); i-- > 0;) {
            if (scopes_[i].kind == Scope::Loop) return i;
            if (!loopOnly && scopes_[i].kind == Scope::Switch) return i;
        }
        return 0;
    }

    void GenScoped(StmtP& s) {
        if (!s) return;
        PushScope(Scope::Block);
        GenStmt(*s);
        PopScope();
    }

    // ---- statements -----------------------------------------------------------------------------------------
    void GenStmt(Stmt& s) {
        loc_ = s.loc;
        switch (s.kind) {
            case SK::Empty: case SK::Checkpoint: return;
            case SK::ForEach: return;   // lowered into a plain For by semantic analysis; never reaches code generation
            case SK::Block:
                PushScope(Scope::Block);
                for (auto& c : s.body) GenStmt(*c);
                PopScope();
                return;
            case SK::ExprStmt: {
                uint32_t mark = next_;
                uint16_t r = GenExpr(*s.expr, -1, false);
                if (s.expr->type != tid::Error && TD(s.expr->type).kind == TypeKind::DynArray && s.expr->kind != EK::Assign) Emit(Op::ArrFree, r);
                FreeTo(mark);
                return;
            }
            case SK::VarDecl: {
                uint32_t vn = s.type != tid::Error ? Slots(s.type) : 1u;
                uint16_t r = Alloc(vn);
                uint32_t after = next_;
                if (s.expr) {
                    uint16_t v = GenExpr(*s.expr, r);
                    if (v != r) MovN(r, v, vn);
                } else if (s.type != tid::Error && TD(s.type).kind == TypeKind::DynArray) {
                    Emit(Op::LoadI, r, 0, 0, 0);   // the empty array
                } else if (s.type != tid::Error) {   // fixed arrays and `T x;` (DesignAdditions AU): every slot starts zeroed
                    std::vector<StructLeaf> leaves;
                    m_.types.Leaves(s.type, leaves);
                    for (const auto& leaf : leaves) EmitZero(r + leaf.slot, leaf.type);
                }
                FreeTo(after);
                if (s.local >= 0) {
                    localReg_[static_cast<size_t>(s.local)] = r;
                    scopes_.back().locals.push_back(s.local);
                }
                return;
            }
            case SK::If: {
                Label elseL, endL;
                GenCond(*s.expr, false, elseL);
                GenScoped(s.thenS);
                if (s.elseS) {
                    Jump(Op::Jmp, 0, 0, endL);
                    Bind(elseL);
                    GenScoped(s.elseS);
                    Bind(endL);
                } else Bind(elseL);
                return;
            }
            case SK::While: {
                Label body, cont, brk;
                Scope loop;
                loop.kind = Scope::Loop; loop.regMark = static_cast<uint16_t>(next_); loop.brk = &brk; loop.cont = &cont;
                scopes_.push_back(loop);
                Jump(Op::Jmp, 0, 0, cont);
                Bind(body);
                GenScoped(s.thenS);
                Bind(cont);
                loc_ = s.loc;
                GenCond(*s.expr, true, body);
                Bind(brk);
                next_ = scopes_.back().regMark;
                scopes_.pop_back();
                return;
            }
            case SK::DoWhile: {
                Label body, cont, brk;
                Scope loop;
                loop.kind = Scope::Loop; loop.regMark = static_cast<uint16_t>(next_); loop.brk = &brk; loop.cont = &cont;
                scopes_.push_back(loop);
                Bind(body);
                GenScoped(s.thenS);
                Bind(cont);
                loc_ = s.loc;
                GenCond(*s.expr, true, body);
                Bind(brk);
                next_ = scopes_.back().regMark;
                scopes_.pop_back();
                return;
            }
            case SK::For: {
                PushScope(Scope::Block);   // owns the init variable
                if (s.init) GenStmt(*s.init);
                Label body, cont, condL, brk;
                Scope loop;
                loop.kind = Scope::Loop; loop.regMark = static_cast<uint16_t>(next_); loop.brk = &brk; loop.cont = &cont;
                scopes_.push_back(loop);
                // A literal limit is hoisted into an anonymous register, which no resume point saves; if the body can
                // suspend, that register would be zero after a snapshot restore and the loop would end early. Such loops
                // take the generic path (compare against the literal each iteration) instead.
                if (FusableFor(s) && !(s.expr->b->kind == EK::IntLit && StmtSuspends(s.thenS.get()))) {
                    // counted loop: guard test on entry, then one fused "increment and branch" per iteration
                    Expr& cond = *s.expr;
                    const TypeId ft = cond.a->type;
                    uint16_t iReg = localReg_[static_cast<size_t>(cond.a->index)];
                    uint16_t limReg;
                    if (cond.b->kind == EK::IntLit) {
                        limReg = Alloc();   // loop-invariant literal limit lives in a register for the whole loop
                        LoadBits(limReg, static_cast<uint64_t>(cond.b->constValue), TD(ft).kind != TypeKind::UInt);
                    } else {
                        limReg = localReg_[static_cast<size_t>(cond.b->index)];
                    }
                    loc_ = s.loc;
                    Jump(Fam(Op::JNLt_I8, ft), iReg, limReg, brk);
                    Bind(body);
                    GenScoped(s.thenS);
                    Bind(cont);
                    loc_ = s.stepExpr->loc;
                    Jump(Fam(Op::IncJLt_I8, ft), iReg, limReg, body);
                    Bind(brk);
                } else {
                    Jump(Op::Jmp, 0, 0, condL);
                    Bind(body);
                    GenScoped(s.thenS);
                    Bind(cont);
                    if (s.stepExpr) {
                        loc_ = s.stepExpr->loc;
                        uint32_t mark = next_;
                        GenExpr(*s.stepExpr, -1, false);
                        FreeTo(mark);
                    }
                    Bind(condL);
                    if (s.expr) GenCond(*s.expr, true, body);
                    else Jump(Op::Jmp, 0, 0, body);
                    Bind(brk);
                }
                next_ = scopes_.back().regMark;
                scopes_.pop_back();
                PopScope();
                return;
            }
            case SK::Unpack: GenUnpack(s); return;
            case SK::Switch: GenSwitch(s); return;
            case SK::Yield: {   // an arm of a match expression: its value goes to the expression's result registers
                const uint16_t yd = yieldDst_.back();
                const uint32_t yn = Slots(s.expr->type), ymark = next_;
                loc_ = s.loc;
                uint16_t r = GenExpr(*s.expr, yd);
                if (r != yd) MovN(yd, r, yn);
                FreeTo(ymark);
                return;
            }
            case SK::Match:
                if (IsStructT(s.type)) GenMatchVariant(s); else GenSwitch(s);
                return;
            case SK::Break: {
                size_t target = FindScope(false);
                EmitDefers(target + 1);
                Jump(Op::Jmp, 0, 0, *scopes_[target].brk);
                return;
            }
            case SK::Continue: {
                size_t target = FindScope(true);
                EmitDefers(target + 1);
                Jump(Op::Jmp, 0, 0, *scopes_[target].cont);
                return;
            }
            case SK::Return: {
                if (s.expr) {
                    uint32_t mark = next_;
                    uint16_t v = GenExpr(*s.expr, retReg_);
                    if (v != retReg_) MovN(retReg_, v, Slots(fs_->ret));
                    FreeTo(mark);
                }
                EmitDefers(0);
                EmitReturnTail();
                return;
            }
            case SK::Defer: {
                uint32_t idx = static_cast<uint32_t>(fi_.cleanups.size());
                CleanupInfo ci;
                ci.id = "defer#" + std::to_string(idx);
                fi_.cleanups.push_back(ci);
                Emit(Op::DeferPush, 0, 0, 0, static_cast<int32_t>(idx));
                Label skip;
                Jump(Op::Jmp, 0, 0, skip);
                fi_.cleanups[idx].pc = Pc();
                GenStmt(*s.thenS);
                loc_ = s.loc;
                Emit(Op::DeferEnd);
                Bind(skip);
                scopes_.back().defers++;
                return;
            }
        }
    }

    // True when evaluating the expression can suspend the coroutine. The language only allows a suspension as the whole
    // expression of a statement (`await`, `x = await ...`, `sync`/`race`/`rush`; `branch` starts tasks but never suspends).
    static bool ExprSuspends(const Expr* e) {
        if (!e) return false;
        if (e->kind == EK::Await) return true;
        if (e->kind == EK::Group) return e->name != "branch";
        if (e->kind == EK::Assign && e->b) return ExprSuspends(e->b.get());
        return false;
    }
    static bool StmtSuspends(const Stmt* s) {
        if (!s) return false;
        switch (s->kind) {
            case SK::Block: for (const auto& c : s->body) if (StmtSuspends(c.get())) return true; return false;
            case SK::VarDecl: case SK::ExprStmt: case SK::Return: case SK::Unpack: return ExprSuspends(s->expr.get());
            case SK::If: return StmtSuspends(s->thenS.get()) || StmtSuspends(s->elseS.get());
            case SK::While: case SK::DoWhile: return StmtSuspends(s->thenS.get());
            case SK::For: return StmtSuspends(s->init.get()) || StmtSuspends(s->thenS.get());
            case SK::Switch: case SK::Match:
                for (const auto& c : s->cases) for (const auto& b : c.body) if (StmtSuspends(b.get())) return true;
                return false;
            default: return false;   // Break / Continue / Defer (cleanups cannot suspend) / Checkpoint / Empty
        }
    }

    // for (...; i < limit; i++) with an integer local `i` and a local-or-literal limit of the same type.
    bool FusableFor(const Stmt& s) const {
        if (!s.expr || !s.stepExpr) return false;
        const Expr& st = *s.stepExpr;
        if (st.kind != EK::Unary || st.op != Tok::PlusPlus || !st.a || st.a->kind != EK::Ident || st.a->ref != Ref::Local) return false;
        const Expr& c = *s.expr;
        if (c.kind != EK::Binary || c.op != Tok::Less || !c.a || !c.b) return false;
        if (c.a->kind != EK::Ident || c.a->ref != Ref::Local || c.a->index != st.a->index) return false;
        TypeKind k = TD(c.a->type).kind;
        if (k != TypeKind::Int && k != TypeKind::UInt) return false;
        if (c.b->type != c.a->type) return false;
        if (c.b->kind == EK::Ident) return c.b->ref == Ref::Local;
        return c.b->kind == EK::IntLit && !c.b->isPoly;
    }

    void GenSwitch(Stmt& s) {
        uint32_t mark = next_;
        uint16_t val = Alloc();
        uint16_t r = GenExpr(*s.expr, val);
        if (r != val) Emit(Op::Mov, val, r);
        uint16_t cst = Alloc();
        const uint16_t eq = s.type == tid::String ? Alloc() : static_cast<uint16_t>(0);
        Label brk;
        std::vector<Label> caseLabels(s.cases.size());
        int defaultIdx = -1;
        for (size_t ci = 0; ci < s.cases.size(); ++ci) {
            if (s.cases[ci].isDefault) defaultIdx = static_cast<int>(ci);
            for (int64_t v : s.cases[ci].values) {
                LoadBits(cst, static_cast<uint64_t>(v), true);
                Jump(Fam(Op::JEq_I8, tid::I64), val, cst, caseLabels[ci]);
            }
            for (const std::string& str : s.cases[ci].strValues) {   // switch over a string: compare with each literal in order
                Emit(Op::LoadStr, cst, 0, 0, StrConst(str));
                Emit(Op::EqStr, eq, val, cst);
                Jump(Op::JmpT, eq, 0, caseLabels[ci]);
            }
        }
        if (defaultIdx >= 0) Jump(Op::Jmp, 0, 0, caseLabels[static_cast<size_t>(defaultIdx)]);
        else Jump(Op::Jmp, 0, 0, brk);
        Scope sw;
        sw.kind = Scope::Switch; sw.regMark = static_cast<uint16_t>(next_); sw.brk = &brk;
        scopes_.push_back(sw);
        for (size_t ci = 0; ci < s.cases.size(); ++ci) {
            Bind(caseLabels[ci]);
            PushScope(Scope::Block);
            for (auto& b : s.cases[ci].body) GenStmt(*b);
            PopScope();
            if (s.kind == SK::Match) Jump(Op::Jmp, 0, 0, brk);   // match arms never fall through
        }
        Bind(brk);
        scopes_.pop_back();
        FreeTo(mark);
    }

    // (T a, U b) = expr;  the targets are fresh locals; the tuple value is built in a temporary and copied out.
    void GenUnpack(Stmt& s) {
        const TypeDesc& td = TD(s.type);
        std::vector<uint16_t> regs(s.unpack.size(), 0);
        for (size_t i = 0; i < s.unpack.size(); ++i)
            if (s.unpackLocals[i] >= 0) regs[i] = Alloc(Slots(td.fields[i].type));
        uint32_t after = next_;
        uint16_t t = Alloc(td.slots);
        uint16_t v = GenExpr(*s.expr, t);
        if (v != t) MovN(t, v, td.slots);
        for (size_t i = 0; i < s.unpack.size(); ++i) {
            if (s.unpackLocals[i] < 0) continue;
            MovN(regs[i], static_cast<uint32_t>(t) + td.fields[i].slot, Slots(td.fields[i].type));
            localReg_[static_cast<size_t>(s.unpackLocals[i])] = regs[i];
            scopes_.back().locals.push_back(s.unpackLocals[i]);
        }
        FreeTo(after);
    }

    // (a, b) = expr;  the right side is evaluated first, then stored left to right.
    uint16_t GenTupleAssign(Expr& e, int dst) {
        const TypeDesc& td = TD(e.type);
        uint32_t mark = next_;
        uint16_t t = Alloc(td.slots);
        uint16_t v = GenExpr(*e.b, t);
        if (v != t) MovN(t, v, td.slots);
        for (size_t i = 0; i < e.a->args.size(); ++i)
            StoreToLvalue(*e.a->args[i], static_cast<uint16_t>(t + td.fields[i].slot), Slots(td.fields[i].type));
        if (dst >= 0) { MovN(static_cast<uint32_t>(dst), t, td.slots); FreeTo(mark); return static_cast<uint16_t>(dst); }
        next_ = static_cast<uint32_t>(t) + td.slots;
        return t;
    }

    // match over an Option / Result: branch on the tag slot, bind the payload by copy at arm entry.
    void GenMatchVariant(Stmt& s) {
        uint32_t mark = next_;
        const uint32_t n = Slots(s.type);
        uint16_t val;
        if (s.expr->kind == EK::Ident && s.expr->ref == Ref::Local) val = localReg_[static_cast<size_t>(s.expr->index)];
        else {
            val = Alloc(n);
            uint16_t v = GenExpr(*s.expr, val);
            if (v != val) MovN(val, v, n);
        }
        loc_ = s.loc;
        Label brk;
        std::vector<Label> arm(s.cases.size());
        int onTrue = -1, onFalse = -1, onDefault = -1;
        for (size_t ci = 0; ci < s.cases.size(); ++ci) {
            if (s.cases[ci].isDefault) onDefault = static_cast<int>(ci);
            for (const VariantPat& p : s.cases[ci].pats) (p.tag ? onTrue : onFalse) = static_cast<int>(ci);
        }
        if (onTrue < 0) onTrue = onDefault;
        if (onFalse < 0) onFalse = onDefault;
        Label& lt = onTrue >= 0 ? arm[static_cast<size_t>(onTrue)] : brk;
        Label& lf = onFalse >= 0 ? arm[static_cast<size_t>(onFalse)] : brk;
        if (&lt == &lf) Jump(Op::Jmp, 0, 0, lt);
        else if (onTrue == 0) Jump(Op::JmpF, val, 0, lf);   // the first arm follows: one branch is enough
        else if (onFalse == 0) Jump(Op::JmpT, val, 0, lt);
        else { Jump(Op::JmpT, val, 0, lt); Jump(Op::Jmp, 0, 0, lf); }
        Scope sw;
        sw.kind = Scope::Switch; sw.regMark = static_cast<uint16_t>(next_); sw.brk = &brk;
        scopes_.push_back(sw);
        for (size_t ci = 0; ci < s.cases.size(); ++ci) {
            Bind(arm[ci]);
            PushScope(Scope::Block);
            for (const VariantPat& p : s.cases[ci].pats) {
                if (p.local < 0) continue;
                const LocalSym& ls = fs_->locals[static_cast<size_t>(p.local)];
                const uint32_t pn = Slots(ls.type);
                uint16_t r = Alloc(pn);
                MovN(r, static_cast<uint32_t>(val) + p.payloadSlot, pn);
                localReg_[static_cast<size_t>(p.local)] = r;
                scopes_.back().locals.push_back(p.local);
            }
            for (auto& b : s.cases[ci].body) GenStmt(*b);
            PopScope();
            Jump(Op::Jmp, 0, 0, brk);
        }
        Bind(brk);
        scopes_.pop_back();
        FreeTo(mark);
    }

    // ---- conditions ---------------------------------------------------------------------------------------------
    // Emits code that jumps to `target` when the condition equals `jumpIfTrue`; falls through otherwise.
    void GenCond(Expr& e, bool jumpIfTrue, Label& target) {
        loc_ = e.loc;
        if (e.kind == EK::BoolLit) {
            if (e.bval == jumpIfTrue) Jump(Op::Jmp, 0, 0, target);
            return;
        }
        if (e.kind == EK::Unary && e.op == Tok::Bang) { GenCond(*e.a, !jumpIfTrue, target); return; }
        if (e.kind == EK::Binary && e.op == Tok::AndAnd) {
            if (jumpIfTrue) {
                Label skip;
                GenCond(*e.a, false, skip);
                GenCond(*e.b, true, target);
                Bind(skip);
            } else {
                GenCond(*e.a, false, target);
                GenCond(*e.b, false, target);
            }
            return;
        }
        if (e.kind == EK::Binary && e.op == Tok::OrOr) {
            if (jumpIfTrue) {
                GenCond(*e.a, true, target);
                GenCond(*e.b, true, target);
            } else {
                Label skip;
                GenCond(*e.a, true, skip);
                GenCond(*e.b, false, target);
                Bind(skip);
            }
            return;
        }
        if (e.kind == EK::Binary && IsCompareOp(e.op) && e.a->type != tid::String && !IsAggregateT(e.a->type) && GenCondK(e, jumpIfTrue, target)) return;
        if (e.kind == EK::Binary && IsCompareOp(e.op) && e.a->type != tid::String && !IsAggregateT(e.a->type)) {
            uint32_t mark = next_;
            uint16_t ra = GenExpr(*e.a, -1);
            uint16_t rb = GenExpr(*e.b, -1);
            FreeTo(mark);
            TypeId t = e.a->type;
            Op op;
            uint16_t x = ra, y = rb;
            switch (e.op) {
                case Tok::EqEq: op = Fam(jumpIfTrue ? Op::JEq_I8 : Op::JNe_I8, t); break;
                case Tok::NotEq: op = Fam(jumpIfTrue ? Op::JNe_I8 : Op::JEq_I8, t); break;
                case Tok::Less: op = Fam(jumpIfTrue ? Op::JLt_I8 : Op::JNLt_I8, t); break;
                case Tok::LessEq: op = Fam(jumpIfTrue ? Op::JLe_I8 : Op::JNLe_I8, t); break;
                case Tok::Greater: op = Fam(jumpIfTrue ? Op::JLt_I8 : Op::JNLt_I8, t); std::swap(x, y); break;
                default: op = Fam(jumpIfTrue ? Op::JLe_I8 : Op::JNLe_I8, t); std::swap(x, y); break;
            }
            Jump(op, x, y, target);
            return;
        }
        uint32_t mark = next_;
        uint16_t r = GenExpr(e, -1);
        FreeTo(mark);
        Jump(jumpIfTrue ? Op::JmpT : Op::JmpF, r, 0, target);
    }

    // reg <cmp> literal: one fused compare-with-constant-and-branch (no constant load, no result register)
    bool GenCondK(Expr& e, bool jumpIfTrue, Label& target) {
        TypeId t = e.a->type;
        const Expr& lit = *e.b;
        Op op = Op::Nop;
        uint32_t bits = 0;
        int32_t k = 0;
        bool isF = OpType(t) == tid::F32 && IsF32Lit(lit);
        if (isF) {
            bits = F32Bits(lit.f32val);
            switch (e.op) {
                case Tok::Less: op = jumpIfTrue ? Op::FJLtK : Op::FJNLtK; break;
                case Tok::LessEq: op = jumpIfTrue ? Op::FJLeK : Op::FJNLeK; break;
                case Tok::Greater: op = jumpIfTrue ? Op::FJGtK : Op::FJNGtK; break;
                case Tok::GreaterEq: op = jumpIfTrue ? Op::FJGeK : Op::FJNGeK; break;
                default: return false;
            }
        } else {
            if (!IsIntT(t) || !SmallIntLiteral(lit, k)) return false;
            bool uns = TD(OpType(t)).kind == TypeKind::UInt;
            if (uns && k < 0) return false;
            bits = static_cast<uint32_t>(k);
            switch (e.op) {
                case Tok::EqEq: op = jumpIfTrue ? Op::JEqK : Op::JNeK; break;
                case Tok::NotEq: op = jumpIfTrue ? Op::JNeK : Op::JEqK; break;
                case Tok::Less: op = uns ? (jumpIfTrue ? Op::JLtKU : Op::JGeKU) : (jumpIfTrue ? Op::JLtKS : Op::JGeKS); break;
                case Tok::LessEq: op = uns ? (jumpIfTrue ? Op::JLeKU : Op::JGtKU) : (jumpIfTrue ? Op::JLeKS : Op::JGtKS); break;
                case Tok::Greater: op = uns ? (jumpIfTrue ? Op::JGtKU : Op::JLeKU) : (jumpIfTrue ? Op::JGtKS : Op::JLeKS); break;
                default: op = uns ? (jumpIfTrue ? Op::JGeKU : Op::JLtKU) : (jumpIfTrue ? Op::JGeKS : Op::JLtKS); break;
            }
        }
        uint32_t mark = next_;
        uint16_t ra = GenExpr(*e.a, -1);
        FreeTo(mark);
        uint32_t i = Emit(op, ra, bits & 0xFFFFu, bits >> 16, target.pos);
        if (target.pos < 0) target.uses.push_back(i);
        return true;
    }

    static bool IsCompareOp(Tok t) {
        return t == Tok::EqEq || t == Tok::NotEq || t == Tok::Less || t == Tok::LessEq || t == Tok::Greater || t == Tok::GreaterEq;
    }

    // ---- expressions ---------------------------------------------------------------------------------------------
    // Returns the register holding the value. If dst >= 0 the value is placed in dst.
    uint16_t Place(uint16_t r, int dst) {
        if (dst >= 0 && r != static_cast<uint16_t>(dst)) { Emit(Op::Mov, static_cast<uint32_t>(dst), r); return static_cast<uint16_t>(dst); }
        return r;
    }
    uint16_t Target(int dst) { return dst >= 0 ? static_cast<uint16_t>(dst) : Alloc(); }

    uint16_t GenExpr(Expr& e, int dst, bool want = true) {
        loc_ = e.loc;
        switch (e.kind) {
            case EK::IntLit: {
                uint16_t d = Target(dst);
                bool sgn = !(TD(e.type).kind == TypeKind::UInt);
                LoadBits(d, static_cast<uint64_t>(e.constValue), sgn);
                return d;
            }
            case EK::FloatLit: {
                uint16_t d = Target(dst);
                uint64_t bits = (e.type == tid::F64) ? Slot::FromF64(e.fval).bits : Slot::FromF32(e.f32val).bits;
                Emit(Op::LoadK, d, 0, 0, Const64(bits));
                return d;
            }
            case EK::BoolLit: {
                uint16_t d = Target(dst);
                Emit(Op::LoadI, d, 0, 0, e.bval ? 1 : 0);
                return d;
            }
            case EK::StringLit: {
                uint16_t d = Target(dst);
                Emit(Op::LoadStr, d, 0, 0, StrConst(e.str));
                return d;
            }
            case EK::Ident: {
                uint32_t n = Slots(e.type);
                if (TD(e.type).kind == TypeKind::DynArray) {
                    // reading an array variable as a value copies it (value semantics); borrows use GenArrRef
                    uint16_t d = Target(dst);
                    uint32_t mk = next_;
                    uint16_t src = GenArrRef(e);
                    Emit(Op::ArrCopy, d, src);
                    FreeTo(mk);
                    return d;
                }
                if (e.ref == Ref::Local) return PlaceN(localReg_[static_cast<size_t>(e.index)], dst, n);
                const GlobalSym& g = sema_.globals[static_cast<size_t>(e.index)];
                uint16_t d = TargetN(dst, n);
                for (uint32_t i = 0; i < n; ++i)
                    Emit(e.ref == Ref::Extern ? Op::LoadX : Op::LoadG, d + i, 0, 0, static_cast<int32_t>(g.slot + i));
                return d;
            }
            case EK::Index: return GenFieldRead(e, dst);
            case EK::InitList: return GenInitList(e, dst);
            case EK::Group: return GenGroup(e, dst);
            case EK::Try: return GenTry(e, dst);
            case EK::MatchExpr: return GenMatchExpr(e, dst);
            case EK::Tuple: break;   // always rewritten into a struct construction by sema (or an assignment target)
            case EK::Member: {
                if (e.ref == Ref::VariantGet) return GenVariantGet(e, dst);
                if (e.ref == Ref::ArrayLength && e.builtin == 1) {   // fixed array whose operand must still be evaluated
                    uint16_t d = Target(dst);
                    uint32_t mk = next_;
                    GenExpr(*e.a, -1);
                    FreeTo(mk);
                    LoadBits(d, static_cast<uint64_t>(e.constValue), false);
                    return d;
                }
                if (e.ref == Ref::ArrayLength) {
                    uint16_t d = Target(dst);
                    uint32_t mk = next_;
                    uint16_t arr = GenArrRef(*e.a);
                    Emit(Op::ArrLen, d, arr);
                    if (e.a->kind != EK::Ident) Emit(Op::ArrFree, arr);   // a discarded temporary
                    FreeTo(mk);
                    return d;
                }
                if (e.ref == Ref::Field) return GenFieldRead(e, dst);
                uint16_t d = Target(dst);
                bool sgn = TD(TD(e.type).underlying).kind == TypeKind::Int;
                LoadBits(d, static_cast<uint64_t>(e.constValue), sgn);
                return d;
            }
            case EK::Unary: return GenUnary(e, dst, want);
            case EK::Binary: return GenBinary(e, dst);
            case EK::Assign: return GenAssign(e, dst, want);
            case EK::Ternary: {
                uint32_t tn = Slots(e.type);
                uint16_t t = Alloc(tn);
                Label elseL, endL;
                GenCond(*e.a, false, elseL);
                uint32_t mark = next_;
                uint16_t v = GenExpr(*e.b, t);
                if (v != t) MovN(t, v, tn);
                FreeTo(mark);
                Jump(Op::Jmp, 0, 0, endL);
                Bind(elseL);
                v = GenExpr(*e.c, t);
                if (v != t) MovN(t, v, tn);
                FreeTo(mark);
                Bind(endL);
                next_ = static_cast<uint32_t>(t) + tn;
                return PlaceN(t, dst, tn);
            }
            case EK::Call: return GenCall(e, dst);
            case EK::Cast: return GenCast(e, dst);
            case EK::Spawn: return GenSpawn(e, dst);
            case EK::Await: return GenAwait(e, dst);
        }
        return 0;
    }

    // Builds the array in fresh temporaries (zero-filled, then the given elements), so the target is never
    // read half-written; nested lists fill their sub-range directly.
    void FillInitList(Expr& e, uint16_t base) {
        const TypeDesc& d = TD(e.type);
        uint32_t es = Slots(d.elem);
        for (size_t i = 0; i < e.args.size(); ++i) {
            Expr& a = *e.args[i];
            uint16_t at = static_cast<uint16_t>(base + i * es);
            if (a.kind == EK::InitList) { FillInitList(a, at); continue; }
            uint32_t mark = next_;
            uint16_t v = GenExpr(a, at);
            if (v != at) MovN(at, v, es);
            FreeTo(mark);
        }
    }
    // true when a value of type t can hold a dynamic-string handle (the string collector must scan arrays of it)
    bool HoldsStrings(TypeId t) const {
        std::vector<StructLeaf> lv;
        m_.types.Leaves(t, lv);
        for (const StructLeaf& l : lv) if (l.type == tid::String) return true;
        return false;
    }
    int32_t ArrStrideOperand(TypeId elem) const {
        const int32_t type = elem <= static_cast<TypeId>(detail::kArrTypeMask) ? static_cast<int32_t>(elem) << detail::kArrTypeShift : 0;
        return static_cast<int32_t>(Slots(elem)) | type | (HoldsStrings(elem) ? 0 : detail::kArrNoStrings);
    }
    uint16_t GenInitList(Expr& e, int dst) {
        if (TD(e.type).kind == TypeKind::DynArray) {
            uint32_t stride = Slots(TD(e.type).elem);
            const int32_t strideOp = ArrStrideOperand(TD(e.type).elem);
            uint16_t t = Alloc();
            Emit(Op::LoadI, t, 0, 0, 0);
            for (auto& a : e.args) {
                uint32_t mk = next_;
                uint16_t base = Alloc(stride);
                uint16_t v = GenExpr(*a, base);
                if (v != base) MovN(base, v, stride);
                Emit(Op::ArrAdd, t, base, 0, strideOp);
                FreeTo(mk);
            }
            next_ = static_cast<uint32_t>(t) + 1;
            return Place(t, dst);
        }
        uint32_t n = Slots(e.type);
        uint16_t t = Alloc(n);
        std::vector<StructLeaf> leaves;
        m_.types.Leaves(e.type, leaves);
        for (const auto& leaf : leaves) EmitZero(t + leaf.slot, leaf.type);
        FillInitList(e, t);
        next_ = static_cast<uint32_t>(t) + n;
        return PlaceN(t, dst, n);
    }

    uint16_t GenFieldRead(Expr& e, int dst) {
        uint32_t n = Slots(e.type);
        if (IsLvChain(e) && HasDynIndex(e)) {
            uint16_t d = TargetN(dst, n);
            uint32_t mark = next_;
            LV l = ResolveLv(e);
            EmitLoadLVRange(l, d, n);
            FreeTo(mark);
            return d;
        }
        if (e.kind == EK::Index && !IsLvChain(e) && TD(e.a->type).kind == TypeKind::DynArray) {
            // element of a computed dynamic array (call result, Clone(), ...): read it, then drop the temporary
            uint16_t d = TargetN(dst, n);
            uint32_t mark = next_;
            uint16_t arr = GenExpr(*e.a, -1);
            uint16_t idx = GenExpr(*e.b, -1);
            loc_ = e.loc;
            if (n == 1) Emit(Op::ArrGet, d, arr, idx);
            else {
                uint16_t off = Alloc();
                Emit(Op::ArrOff, off, arr, idx, static_cast<int32_t>(n));
                for (uint32_t i = 0; i < n; ++i) Emit(Op::ArrLd, d + i, arr, off, static_cast<int32_t>(i));
            }
            Emit(Op::ArrFree, arr);
            FreeTo(mark);
            return d;
        }
        if (e.kind == EK::Index && !IsLvChain(e)) {
            // element of a computed array value (call result, conditional, ...)
            uint16_t d = TargetN(dst, n);
            uint32_t mark = next_;
            uint16_t b = GenExpr(*e.a, -1);
            if (e.b->kind == EK::IntLit) {
                MovN(d, static_cast<uint32_t>(b) + static_cast<uint32_t>(e.b->constValue) * n, n);
            } else {
                uint16_t idx = GenExpr(*e.b, -1);
                uint16_t off = Alloc();
                loc_ = e.loc;
                Emit(Op::IdxMul, off, idx, static_cast<uint16_t>(n), static_cast<int32_t>(TD(e.a->type).count));
                for (uint32_t i = 0; i < n; ++i) Emit(Op::LdIdx, d + i, b, off, static_cast<int32_t>(i));
            }
            FreeTo(mark);
            return d;
        }
        if (IsLvChain(e)) {
            LV l = ResolveLv(e);
            if (l.kind == LV::Reg) return PlaceN(static_cast<uint16_t>(l.index), dst, n);
            uint16_t d = TargetN(dst, n);
            for (uint32_t i = 0; i < n; ++i)
                Emit(l.kind == LV::Extern ? Op::LoadX : Op::LoadG, d + i, 0, 0, static_cast<int32_t>(l.index + i));
            return d;
        }
        // field of a computed struct value (call result, conditional, ...): the temporary stays allocated
        uint32_t mark = next_;
        uint16_t b = GenExpr(*e.a, -1);
        uint16_t r = static_cast<uint16_t>(b + e.constValue);
        if (dst >= 0) { MovN(static_cast<uint32_t>(dst), r, n); FreeTo(mark); return static_cast<uint16_t>(dst); }
        return r;
    }

    // Builds the value in fresh temporaries first, so `p = Pair(p.b, p.a)` never reads a half-written target.
    uint16_t GenStructCtor(Expr& e, int dst) {
        const TypeDesc& d = TD(e.type);
        uint32_t n = d.slots;
        uint32_t mark = next_;
        uint16_t t = Alloc(n);
        if (e.args.empty()) {
            std::vector<StructLeaf> leaves;
            m_.types.Leaves(e.type, leaves);
            for (const auto& leaf : leaves) EmitZero(t + leaf.slot, leaf.type);
        } else {
            for (size_t i = 0; i < e.args.size(); ++i) {
                uint32_t m2 = next_;
                uint16_t at = static_cast<uint16_t>(t + d.fields[i].slot);
                if (!e.args[i]) {   // Option / Result payload that is not present
                    std::vector<StructLeaf> leaves;
                    m_.types.Leaves(d.fields[i].type, leaves);
                    for (const auto& leaf : leaves) EmitZero(at + leaf.slot, leaf.type);
                    continue;
                }
                uint16_t v = GenExpr(*e.args[i], at);
                if (v != at) MovN(at, v, Slots(d.fields[i].type));
                FreeTo(m2);
            }
        }
        if (dst >= 0) { MovN(static_cast<uint32_t>(dst), t, n); FreeTo(mark); return static_cast<uint16_t>(dst); }
        next_ = static_cast<uint32_t>(t) + n;
        return t;
    }

    uint16_t GenStructEq(Expr& e, int dst) {
        uint32_t mark = next_;
        uint16_t a = GenExpr(*e.a, -1);
        uint16_t b = GenExpr(*e.b, -1);
        std::vector<StructLeaf> leaves;
        m_.types.Leaves(e.a->type, leaves);
        uint16_t acc = Alloc();
        uint16_t tmp = Alloc();
        for (size_t i = 0; i < leaves.size(); ++i) {
            const StructLeaf& lf = leaves[i];
            uint16_t out = i == 0 ? acc : tmp;
            if (lf.type == tid::String) Emit(Op::EqStr, out, a + lf.slot, b + lf.slot);
            else Emit(Fam(Op::Eq_I8, lf.type), out, a + lf.slot, b + lf.slot);
            if (i != 0) Emit(Op::BAnd, acc, acc, tmp);
        }
        if (e.op == Tok::NotEq) Emit(Op::Not, acc, acc);
        FreeTo(mark);
        uint16_t d = Target(dst);
        if (d != acc) Emit(Op::Mov, d, acc);
        return d;
    }

    // `a == b` / `a != b` on dynamic arrays: equal lengths, then every element equal (leaf by leaf, like a struct).
    // Neither operand is copied (array variables are borrowed); the loop stops at the first difference.
    uint16_t GenDynArrayEq(Expr& e, int dst) {
        const uint32_t mark = next_;
        const uint16_t a = GenArrRef(*e.a);
        const uint16_t b = GenArrRef(*e.b);
        const TypeId et = TD(e.a->type).elem;
        const uint32_t stride = Slots(et);
        std::vector<StructLeaf> leaves;
        m_.types.Leaves(et, leaves);
        const uint16_t acc = Alloc(), la = Alloc(), lb = Alloc(), i = Alloc(), tmp = Alloc();
        Label end, body;
        Emit(Op::ArrLen, la, a);
        Emit(Op::ArrLen, lb, b);
        Emit(Fam(Op::Eq_I8, tid::U64), acc, la, lb);
        if (!leaves.empty() && stride > 0) {
            const uint16_t x = Alloc(stride), y = Alloc(stride);
            Jump(Op::JmpF, acc, 0, end);                       // different lengths: not equal
            Emit(Op::LoadI, i, 0, 0, 0);
            Jump(Fam(Op::JNLt_I8, tid::U64), i, la, end);      // both empty: equal
            Bind(body);
            if (stride == 1) { Emit(Op::ArrGet, x, a, i); Emit(Op::ArrGet, y, b, i); }
            else { Emit(Op::ArrLdN, x, a, i, static_cast<int32_t>(stride)); Emit(Op::ArrLdN, y, b, i, static_cast<int32_t>(stride)); }
            for (size_t k = 0; k < leaves.size(); ++k) {
                const StructLeaf& lf = leaves[k];
                const uint16_t out = k == 0 ? acc : tmp;
                if (lf.type == tid::String) Emit(Op::EqStr, out, x + lf.slot, y + lf.slot);
                else Emit(Fam(Op::Eq_I8, lf.type), out, x + lf.slot, y + lf.slot);
                if (k != 0) Emit(Op::BAnd, acc, acc, tmp);
            }
            Jump(Op::JmpF, acc, 0, end);                       // first difference ends the loop
            Jump(Fam(Op::IncJLt_I8, tid::U64), i, la, body);
        }
        Bind(end);
        if (e.op == Tok::NotEq) Emit(Op::Not, acc, acc);
        FreeTo(mark);
        const uint16_t d = Target(dst);
        if (d != acc) Emit(Op::Mov, d, acc);
        return d;
    }

    // Span<T> from an array variable (a borrow: no copy), or Span<T> -> ReadOnlySpan<T> (same layout).
    uint16_t GenSpanCast(Expr& e, int dst) {
        uint32_t mark = next_;
        uint16_t d = TargetN(dst, 3);
        const uint32_t keep = next_;
        if (TD(e.a->type).kind == TypeKind::DynArray) {
            uint16_t arr = GenArrRef(*e.a);
            Emit(Op::ArrLen, d + 2, arr);
            Emit(Op::LoadI, d + 1, 0, 0, 0);
            Emit(Op::Mov, d, arr);
        } else {
            uint16_t s = GenExpr(*e.a, static_cast<int>(d));
            if (s != d) MovN(d, s, 3);
        }
        if (dst >= 0) { FreeTo(mark); return static_cast<uint16_t>(dst); }
        FreeTo(keep);
        return d;
    }

    // Evaluates the (start[, length]) arguments of a Slice into two consecutive registers; `spanLen` is the span's length
    // register (used for Slice(start): length = span length - start; a start past the end gives a negative length, which faults).
    uint16_t GenSliceArgs(std::vector<ExprP>& args, uint16_t spanLen) {
        uint16_t pair = Alloc(2);
        for (size_t i = 0; i < args.size(); ++i) {
            uint32_t mk = next_;
            const uint16_t slot = static_cast<uint16_t>(pair + i);
            uint16_t v = GenExpr(*args[i], static_cast<int>(slot));
            if (v != slot) Emit(Op::Mov, slot, v);
            FreeTo(mk);
        }
        if (args.size() == 1) Emit(Fam(Op::Sub_I8, tid::I64), pair + 1, spanLen, pair);
        return pair;
    }

    // span.Slice(start[, length]) and array.Slice(start, length)
    // span.Fill(value) / span.CopyTo(destination): one op over the whole range (e.index = slots per element)
    uint16_t GenSpanBulk(Expr& e) {
        const uint32_t mark = next_;
        const uint16_t sp = GenExpr(*e.a, -1);
        const uint16_t other = GenExpr(*e.args[0], -1);
        loc_ = e.loc;
        Emit(e.builtin == 10 ? Op::SpanFill : Op::SpanCopy, sp, other, 0, e.index);
        FreeTo(mark);
        return 0;
    }

    uint16_t GenSlice(Expr& e, int dst) {
        loc_ = e.loc;
        uint32_t mark = next_;
        uint16_t d = TargetN(dst, 3);
        const uint32_t keep = next_;
        uint16_t src;
        if (e.ref == Ref::ArrayMethod) {   // view the whole array first
            src = Alloc(3);
            uint16_t arr = GenArrRef(*e.a);
            Emit(Op::ArrLen, src + 2, arr);
            Emit(Op::LoadI, src + 1, 0, 0, 0);
            Emit(Op::Mov, src, arr);
        } else {
            src = GenArrRef(*e.a);
        }
        uint16_t pair = GenSliceArgs(e.args, static_cast<uint16_t>(src + 2));
        loc_ = e.loc;
        Emit(Op::SpanSlice, d, src, pair);
        if (dst >= 0) { FreeTo(mark); return static_cast<uint16_t>(dst); }
        FreeTo(keep);
        return d;
    }

    uint16_t GenCast(Expr& e, int dst) {
        if (m_.types.IsSpan(e.type)) return GenSpanCast(e, dst);
        uint32_t mark = next_;
        uint16_t src = GenExpr(*e.a, -1);
        FreeTo(mark);
        TypeId from = OpType(e.implicitCast ? e.castFrom : e.a->type);
        TypeId to = OpType(e.type);
        uint16_t d = Target(dst);
        bool noop = from == to || (TD(from).kind == TypeKind::Handle && TD(to).kind == TypeKind::Handle);   // a handle upcast keeps the value
        if (!noop && IsIntT(from) && IsIntT(to)) {
            bool fs = IsSignedT(from), ts = IsSignedT(to);
            uint8_t bf = TD(from).bits, bt = TD(to).bits;
            if ((fs == ts && bt > bf) || (!fs && ts && bt > bf)) noop = true;   // lossless widening keeps the slot value
        }
        if (noop) {
            if (dst < 0) {   // value is unchanged: reuse the operand register, emit nothing
                next_ = (src >= mark) ? static_cast<uint32_t>(src) + 1 : mark;
                return src;
            }
            if (d != src) Emit(Op::Mov, d, src);
        } else {
            Emit(Op::Cvt, d, src, 0, static_cast<int32_t>((from << 8) | to));
        }
        return d;
    }

    uint16_t GenUnary(Expr& e, int dst, bool want) {
        Tok op = e.op;
        if (op == Tok::PlusPlus || op == Tok::MinusMinus) return GenIncDec(e, dst, want);
        uint32_t mark = next_;
        uint16_t a = GenExpr(*e.a, -1);
        FreeTo(mark);
        uint16_t d = Target(dst);
        if (op == Tok::Plus) { if (d != a) Emit(Op::Mov, d, a); return d; }
        if (op == Tok::Minus) Emit(Fam(Op::Neg_I8, e.type), d, a);
        else if (op == Tok::Bang) Emit(Op::Not, d, a);
        else Emit(Fam(Op::BNot_I8, e.type), d, a);
        return d;
    }

    void EmitAddConst(TypeId t, uint16_t d, uint16_t src, int32_t k) {
        if (IsIntT(t)) { Emit(Fam(Op::AddK_I8, t), d, src, 0, k); return; }
        uint16_t c = Alloc();
        uint64_t bits = OpType(t) == tid::F64 ? Slot::FromF64(static_cast<double>(k)).bits : Slot::FromF32(static_cast<float>(k)).bits;
        Emit(Op::LoadK, c, 0, 0, Const64(bits));
        Emit(Fam(Op::Add_I8, t), d, src, c);
        next_ = c;
    }

    uint16_t GenIncDec(Expr& e, int dst, bool want) {
        TypeId t = e.type;
        int32_t k = e.op == Tok::PlusPlus ? 1 : -1;
        Expr& lv = *e.a;
        uint32_t mark = next_;
        LV l = ResolveLv(lv);
        if (l.kind == LV::Reg && l.dyn < 0 && l.fidx < 0) {
            uint16_t r = static_cast<uint16_t>(l.index);
            if (e.postfix && want) {
                uint16_t old = Alloc();
                Emit(Op::Mov, old, r);
                EmitAddConst(t, r, r, k);
                next_ = static_cast<uint32_t>(old) + 1;
                return Place(old, dst);
            }
            EmitAddConst(t, r, r, k);
            FreeTo(mark);
            return Place(r, dst);
        }
        uint16_t cur = Alloc();
        EmitLoadLV(l, cur, 0);
        uint16_t nv = cur;
        uint16_t old = cur;
        if (e.postfix && want) { nv = Alloc(); }
        EmitAddConst(t, nv, cur, k);
        EmitStoreLV(l, nv, 0);
        uint16_t result = (e.postfix && want) ? old : nv;
        next_ = static_cast<uint32_t>(std::max(cur, nv)) + 1;
        FreeTo(mark);
        uint16_t d = Target(dst);
        if (d != result) Emit(Op::Mov, d, result);
        return d;
    }

    bool SmallIntLiteral(const Expr& e, int32_t& out) const {
        if (e.kind != EK::IntLit || !IsIntT(e.type)) return false;
        int64_t v = e.constValue;
        if (v < std::numeric_limits<int32_t>::min() + 1 || v > std::numeric_limits<int32_t>::max()) return false;
        out = static_cast<int32_t>(v);
        return true;
    }

    static uint32_t F32Bits(float f) { uint32_t u; std::memcpy(&u, &f, sizeof u); return u; }
    bool IsF32Lit(const Expr& e) const { return e.kind == EK::FloatLit && e.type == tid::F32; }

    // Emits d = a <op> literal using a constant-operand instruction. Returns false when no such form exists.
    bool EmitBinK(Tok op, TypeId t, uint16_t d, uint16_t a, const Expr& lit) {
        int32_t k = 0;
        if (OpType(t) == tid::F32 && IsF32Lit(lit)) {
            Op o;
            switch (op) {
                case Tok::Plus: o = Op::FAddK; break;
                case Tok::Minus: o = Op::FSubK; break;
                case Tok::Star: o = Op::FMulK; break;
                case Tok::Slash: o = Op::FDivK; break;
                default: return false;
            }
            Emit(o, d, a, 0, static_cast<int32_t>(F32Bits(lit.f32val)));
            return true;
        }
        if (!IsIntT(t) || !SmallIntLiteral(lit, k)) return false;
        switch (op) {
            case Tok::Star: Emit(Fam(Op::MulK_I8, t), d, a, 0, k); return true;
            case Tok::Slash: if (k < 1) return false; Emit(Fam(Op::DivK_I8, t), d, a, 0, k); return true;
            case Tok::Percent: if (k < 1) return false; Emit(Fam(Op::ModK_I8, t), d, a, 0, k); return true;
            case Tok::Amp: Emit(Op::BAndK, d, a, 0, k); return true;
            case Tok::Pipe: Emit(Op::BOrK, d, a, 0, k); return true;
            case Tok::Caret: Emit(Op::BXorK, d, a, 0, k); return true;
            default: return false;
        }
    }
    // Quick test used before generating operands.
    bool HasBinK(Tok op, TypeId t, const Expr& lit) const {
        int32_t k = 0;
        if (OpType(t) == tid::F32 && IsF32Lit(lit)) return op == Tok::Plus || op == Tok::Minus || op == Tok::Star || op == Tok::Slash;
        if (!IsIntT(t) || !SmallIntLiteral(lit, k)) return false;
        switch (op) {
            case Tok::Star: case Tok::Amp: case Tok::Pipe: case Tok::Caret: return true;
            case Tok::Slash: case Tok::Percent: return k >= 1;
            default: return false;
        }
    }

    uint16_t GenBinary(Expr& e, int dst) {
        Tok op = e.op;
        if (op == Tok::AndAnd || op == Tok::OrOr) {
            uint16_t t = Alloc();
            Label end;
            uint32_t mark = next_;
            uint16_t a = GenExpr(*e.a, t);
            if (a != t) Emit(Op::Mov, t, a);
            FreeTo(mark);
            Jump(op == Tok::AndAnd ? Op::JmpF : Op::JmpT, t, 0, end);
            uint16_t b = GenExpr(*e.b, t);
            if (b != t) Emit(Op::Mov, t, b);
            FreeTo(mark);
            Bind(end);
            next_ = static_cast<uint32_t>(t) + 1;
            return Place(t, dst);
        }
        TypeId ot = e.a->type;
        if ((op == Tok::EqEq || op == Tok::NotEq) && (IsStructT(ot) || TD(ot).kind == TypeKind::Array)) return GenStructEq(e, dst);   // a fixed array is flat slots: leaf-wise
        if ((op == Tok::EqEq || op == Tok::NotEq) && TD(ot).kind == TypeKind::DynArray) return GenDynArrayEq(e, dst);
        // add / subtract an immediate
        int32_t k = 0;
        if ((op == Tok::Plus || op == Tok::Minus) && IsIntT(e.type) && SmallIntLiteral(*e.b, k)) {
            uint32_t mark = next_;
            uint16_t a = GenExpr(*e.a, -1);
            FreeTo(mark);
            uint16_t d = Target(dst);
            Emit(Fam(Op::AddK_I8, e.type), d, a, 0, op == Tok::Plus ? k : -k);
            return d;
        }
        // literal operand: use a constant-operand instruction (a literal on the left is swapped for commutative operators)
        {
            Expr* reg = e.a.get();
            Expr* lit = e.b.get();
            bool commutes = op == Tok::Plus || op == Tok::Star || op == Tok::Amp || op == Tok::Pipe || op == Tok::Caret;
            if (commutes && !HasBinK(op, e.type, *lit) && HasBinK(op, e.type, *reg)) std::swap(reg, lit);
            if (e.type != tid::String && HasBinK(op, e.type, *lit)) {
                uint32_t mk = next_;
                uint16_t a = GenExpr(*reg, -1);
                FreeTo(mk);
                uint16_t d = Target(dst);
                EmitBinK(op, e.type, d, a, *lit);
                return d;
            }
        }
        // a chain of three or more string operands joined by '+' builds the result once (one intern, no partial strings)
        if (op == Tok::Plus && e.type == tid::String && e.a->kind == EK::Binary && e.a->op == Tok::Plus && e.a->type == tid::String &&
            e.a->a->type == tid::String && e.a->b->type == tid::String && e.b->type == tid::String) {
            std::vector<Expr*> parts;
            Expr* cur = &e;
            while (cur->kind == EK::Binary && cur->op == Tok::Plus && cur->type == tid::String && cur->a->type == tid::String && cur->b->type == tid::String) {
                parts.push_back(cur->b.get());
                cur = cur->a.get();
            }
            parts.push_back(cur);
            std::reverse(parts.begin(), parts.end());
            if (parts.size() <= detail::kMaxConcatOperands) {
                uint32_t mark = next_;
                const uint32_t cnt = static_cast<uint32_t>(parts.size());
                uint16_t base = Alloc(cnt);
                for (uint32_t i = 0; i < cnt; ++i) {
                    uint16_t r = GenExpr(*parts[i], base + static_cast<int>(i));
                    if (r != base + i) Emit(Op::Mov, base + i, r);
                }
                loc_ = e.loc;
                FreeTo(mark);
                uint16_t d = Target(dst);
                Emit(Op::ConcatN, d, base, cnt);
                return d;
            }
        }
        uint32_t mark = next_;
        uint16_t a = GenExpr(*e.a, -1);
        uint16_t b = GenExpr(*e.b, -1);
        FreeTo(mark);
        uint16_t d = Target(dst);
        switch (op) {
            case Tok::Plus:
                if (e.type == tid::String) Emit(Op::Concat, d, a, b); else Emit(Fam(Op::Add_I8, e.type), d, a, b);
                break;
            case Tok::Minus: Emit(Fam(Op::Sub_I8, e.type), d, a, b); break;
            case Tok::Star: Emit(Fam(Op::Mul_I8, e.type), d, a, b); break;
            case Tok::Slash: Emit(Fam(Op::Div_I8, e.type), d, a, b); break;
            case Tok::Percent: Emit(Fam(Op::Mod_I8, e.type), d, a, b); break;
            case Tok::Amp: Emit(Op::BAnd, d, a, b); break;
            case Tok::Pipe: Emit(Op::BOr, d, a, b); break;
            case Tok::Caret: Emit(Op::BXor, d, a, b); break;
            case Tok::Shl: Emit(Fam(Op::Shl_I8, e.type), d, a, b); break;
            case Tok::Shr: Emit(Fam(Op::Shr_I8, e.type), d, a, b); break;
            case Tok::EqEq: if (ot == tid::String) Emit(Op::EqStr, d, a, b); else Emit(Fam(Op::Eq_I8, ot), d, a, b); break;
            case Tok::NotEq: if (ot == tid::String) Emit(Op::NeStr, d, a, b); else Emit(Fam(Op::Ne_I8, ot), d, a, b); break;
            case Tok::Less: Emit(Fam(Op::Lt_I8, ot), d, a, b); break;
            case Tok::LessEq: Emit(Fam(Op::Le_I8, ot), d, a, b); break;
            case Tok::Greater: Emit(Fam(Op::Lt_I8, ot), d, b, a); break;
            case Tok::GreaterEq: Emit(Fam(Op::Le_I8, ot), d, b, a); break;
            default: break;
        }
        return d;
    }

    uint16_t GenAssign(Expr& e, int dst, bool want) {
        if (e.a->kind == EK::Tuple) return GenTupleAssign(e, dst);
        Expr& lv = *e.a;
        Tok base = e.op;
        bool compound = base != Tok::Assign;
        Tok bop = Tok::Assign;
        switch (e.op) {
            case Tok::PlusAssign: bop = Tok::Plus; break;
            case Tok::MinusAssign: bop = Tok::Minus; break;
            case Tok::StarAssign: bop = Tok::Star; break;
            case Tok::SlashAssign: bop = Tok::Slash; break;
            case Tok::PercentAssign: bop = Tok::Percent; break;
            case Tok::AmpAssign: bop = Tok::Amp; break;
            case Tok::PipeAssign: bop = Tok::Pipe; break;
            case Tok::CaretAssign: bop = Tok::Caret; break;
            case Tok::ShlAssign: bop = Tok::Shl; break;
            case Tok::ShrAssign: bop = Tok::Shr; break;
            default: break;
        }
        TypeId t = lv.type;
        uint32_t n = Slots(t);
        uint32_t mark = next_;
        if (TD(t).kind == TypeKind::DynArray && lv.kind == EK::Ident) {
            // build the new value first (it may read the old one), then release the old buffer and store
            uint16_t v = GenExpr(*e.b, -1);
            if (lv.ref == Ref::Local) {
                uint16_t r = localReg_[static_cast<size_t>(lv.index)];
                Emit(Op::ArrFree, r);
                Emit(Op::Mov, r, v);
                FreeTo(mark);
                return Place(r, dst);
            }
            int32_t slot = static_cast<int32_t>(sema_.globals[static_cast<size_t>(lv.index)].slot);
            uint16_t old = Alloc();
            Emit(Op::LoadG, old, 0, 0, slot);
            Emit(Op::ArrFree, old);
            Emit(Op::StoreG, v, 0, 0, slot);
            uint16_t keep = v;
            FreeTo(mark);
            uint16_t d = Target(dst);
            if (d != keep) Emit(Op::Mov, d, keep);
            return d;
        }
        LV l = ResolveLv(lv);
        if (l.kind == LV::Reg && l.dyn < 0 && l.fidx < 0) {
            uint16_t r = static_cast<uint16_t>(l.index);
            if (!compound) {
                uint16_t v = GenExpr(*e.b, r);
                if (v != r) MovN(r, v, n);
            } else {
                EmitCompound(bop, t, r, r, *e.b);
            }
            FreeTo(mark);
            (void)want;
            return PlaceN(r, dst, n);
        }
        uint16_t val = Alloc(n);
        if (!compound) {
            uint16_t v = GenExpr(*e.b, val);
            if (v != val) MovN(val, v, n);
        } else {
            EmitLoadLV(l, val, 0);
            EmitCompound(bop, t, val, val, *e.b);
        }
        EmitStoreLVRange(l, val, n);
        next_ = static_cast<uint32_t>(val) + n;
        uint16_t d = PlaceN(val, dst, n);
        if (dst < 0) return d;
        FreeTo(mark);
        return d;
    }

    // d = lhsReg <op> rhs
    void EmitCompound(Tok bop, TypeId t, uint16_t d, uint16_t lhsReg, Expr& rhs) {
        int32_t k = 0;
        if ((bop == Tok::Plus || bop == Tok::Minus) && IsIntT(t) && SmallIntLiteral(rhs, k)) {
            Emit(Fam(Op::AddK_I8, t), d, lhsReg, 0, bop == Tok::Plus ? k : -k);
            return;
        }
        if (t != tid::String && HasBinK(bop, t, rhs)) { EmitBinK(bop, t, d, lhsReg, rhs); return; }
        uint32_t mark = next_;
        uint16_t b = GenExpr(rhs, -1);
        FreeTo(mark);
        switch (bop) {
            case Tok::Plus: if (t == tid::String) Emit(Op::Concat, d, lhsReg, b); else Emit(Fam(Op::Add_I8, t), d, lhsReg, b); break;
            case Tok::Minus: Emit(Fam(Op::Sub_I8, t), d, lhsReg, b); break;
            case Tok::Star: Emit(Fam(Op::Mul_I8, t), d, lhsReg, b); break;
            case Tok::Slash: Emit(Fam(Op::Div_I8, t), d, lhsReg, b); break;
            case Tok::Percent: Emit(Fam(Op::Mod_I8, t), d, lhsReg, b); break;
            case Tok::Amp: Emit(Op::BAnd, d, lhsReg, b); break;
            case Tok::Pipe: Emit(Op::BOr, d, lhsReg, b); break;
            case Tok::Caret: Emit(Op::BXor, d, lhsReg, b); break;
            case Tok::Shl: Emit(Fam(Op::Shl_I8, t), d, lhsReg, b); break;
            case Tok::Shr: Emit(Fam(Op::Shr_I8, t), d, lhsReg, b); break;
            default: break;
        }
    }

    // Evaluates call arguments into consecutive registers starting at a fresh base; returns the base. Struct
    // arguments occupy one register per slot. `minSlots` reserves room for a multi-slot result.
    uint16_t GenArgs(std::vector<ExprP>& args, uint32_t minSlots = 1, bool borrow = false) {
        uint32_t total = 0;
        for (const auto& a : args) total += Slots(a->type);
        uint16_t base = Alloc(std::max<uint32_t>(std::max<uint32_t>(total, minSlots), 1));
        uint32_t off = 0;
        for (size_t i = 0; i < args.size(); ++i) {
            uint32_t n = Slots(args[i]->type);
            uint32_t mark = next_;
            uint16_t at = static_cast<uint16_t>(base + off);
            // plain calls borrow dynamic-array variables (no copy); spawned coroutines get their own copy
            uint16_t r = (borrow && args[i]->kind == EK::Ident && TD(args[i]->type).kind == TypeKind::DynArray)
                             ? GenArrRef(*args[i]) : GenExpr(*args[i], static_cast<int>(at));
            if (r != at) MovN(at, r, n);
            FreeTo(mark);
            off += n;
        }
        return base;
    }

    // Insert / RemoveSwapAt / Reverse / Swap / IndexOf / Contains / Sort / RemoveRange / AddRange / Remove (e.builtin 20..29) through Op::ArrAlgo.
    // The argument block (indices, then the element or search value) is built in consecutive registers; IndexOf and Contains read
    // their result back from its first register.
    uint16_t GenArrayAlgo(Expr& e, int dst) {
        loc_ = e.loc;
        const TypeId elemT = TD(e.a->type).elem;
        const uint32_t stride = Slots(elemT);
        const bool isMap = e.builtin >= 30 && e.builtin <= 34;
        const bool returns = e.builtin == 24 || e.builtin == 25 || e.builtin == 29 || (e.builtin >= 30 && e.builtin <= 32) || e.builtin == 34 || e.builtin >= 60;
        const bool optResult = e.builtin == 34;   // TryGet: an Option<V> of `stride` slots
        const uint16_t d = optResult ? TargetN(dst, stride) : returns ? Target(dst) : static_cast<uint16_t>(0);
        const uint32_t mark = next_;
        const bool global = e.a->ref != Ref::Local;
        // Map operations evaluate the key / value first and fetch the array afterwards, so that a call in an argument which
        // changes a global map (it may even allocate the buffer of an empty one) is not overwritten by a stale handle.
        uint16_t arr = isMap ? static_cast<uint16_t>(0) : GenArrRef(*e.a);
        uint32_t kind = kKindBits;
        switch (TD(elemT).kind) {
            case TypeKind::String: kind = kKindString; break;
            case TypeKind::Float: kind = elemT == tid::F32 ? kKindF32 : kKindF64; break;
            case TypeKind::Int: case TypeKind::Enum: kind = kKindSigned; break;
            default: break;
        }
        if (isMap) {   // Map<K, V>: the element is the entry {key, value}; the search kind is that of the key
            const TypeId keyT = TD(elemT).fields[0].type;
            switch (TD(keyT).kind) {
                case TypeKind::String: kind = kKindString; break;
                case TypeKind::Int: case TypeKind::Enum: kind = kKindSigned; break;
                default: kind = kKindBits; break;
            }
        }
        uint32_t sub = 0, argSlots = 0;
        switch (e.builtin) {
            case 30: sub = kAlgoMapGet; argSlots = 1; break;
            case 31: sub = kAlgoMapHas; argSlots = 1; break;
            case 32: sub = kAlgoMapRemove; argSlots = 1; break;
            case 33: sub = kAlgoMapSet; argSlots = stride; break;
            case 34: sub = kAlgoMapTryGet; argSlots = stride; break;
            case 20: sub = kAlgoInsert; argSlots = 1 + stride; break;
            case 21: sub = kAlgoSwapRemove; argSlots = 1; break;
            case 22: sub = kAlgoReverse; break;
            case 23: sub = kAlgoSwap; argSlots = 2; break;
            case 24: sub = kAlgoIndexOf; argSlots = 1; break;
            case 25: sub = kAlgoContains; argSlots = 1; break;
            case 26: sub = kAlgoSort; break;
            case 28: sub = kAlgoAddRange; argSlots = 3; break;
            case 29: sub = kAlgoRemove; argSlots = 1; break;
            case 60: sub = kAlgoSum; argSlots = 1; break;
            case 61: sub = kAlgoMin; argSlots = 1; break;
            case 62: sub = kAlgoMax; argSlots = 1; break;
            default: sub = kAlgoRemoveRange; argSlots = 2; break;
        }
        const uint16_t base = argSlots ? Alloc(argSlots) : static_cast<uint16_t>(0);
        auto put = [&](Expr& arg, uint32_t reg, uint32_t slots) {
            uint16_t r = GenExpr(arg, static_cast<int>(reg));
            if (r != reg) MovN(static_cast<uint16_t>(reg), r, slots);
        };
        switch (e.builtin) {
            case 20: put(*e.args[0], base, 1); put(*e.args[1], base + 1u, stride); break;
            case 21: case 24: case 25: case 29: case 30: case 31: case 32: case 34: put(*e.args[0], base, 1); break;
            case 33: put(*e.args[0], base, 1); put(*e.args[1], base + 1u, stride - 1); break;
            case 28: put(*e.args[0], base, 3); break;
            case 23: case 27: put(*e.args[0], base, 1); put(*e.args[1], base + 1u, 1); break;
            default: break;
        }
        loc_ = e.loc;
        if (isMap) arr = GenArrRef(*e.a);
        Emit(Op::ArrAlgo, arr, base, static_cast<uint16_t>(sub | (kind << 8)), ArrStrideOperand(elemT));
        if (optResult) MovN(d, base, stride);
        else if (returns) Emit(Op::Mov, d, base);
        if (global && !returns) Emit(Op::StoreG, arr, 0, 0, static_cast<int32_t>(sema_.globals[static_cast<size_t>(e.a->index)].slot));
        FreeTo(mark);
        return returns ? d : static_cast<uint16_t>(dst >= 0 ? dst : 0);
    }

    // Resize / Reserve / Add / RemoveAt / Clear (in place on the variable) and Clone. e.builtin: 1..6.
    uint16_t GenArrayMethod(Expr& e, int dst) {
        loc_ = e.loc;
        if (e.builtin >= 20) return GenArrayAlgo(e, dst);
        uint32_t stride = Slots(TD(e.a->type).elem);
        const int32_t strideOp = ArrStrideOperand(TD(e.a->type).elem);
        if (e.builtin == 6) {
            uint16_t d = Target(dst);
            uint32_t mk = next_;
            uint16_t arr = GenArrRef(*e.a);
            Emit(Op::ArrCopy, d, arr);
            if (e.a->kind != EK::Ident) Emit(Op::ArrFree, arr);
            FreeTo(mk);
            return d;
        }
        uint32_t mark = next_;
        const Expr& rv = *e.a;
        bool global = rv.ref != Ref::Local;
        uint16_t arr = GenArrRef(*e.a);   // the own register of a local, or a temporary loaded from the global
        switch (e.builtin) {
            case 1: case 2: case 4: {
                uint16_t n = GenExpr(*e.args[0], -1);
                Emit(e.builtin == 1 ? Op::ArrResize : e.builtin == 2 ? Op::ArrReserve : Op::ArrRemove, arr, n, 0, e.builtin == 4 ? static_cast<int32_t>(stride) : strideOp);
                break;
            }
            case 3: {
                uint16_t base = Alloc(stride);
                uint16_t v = GenExpr(*e.args[0], base);
                if (v != base) MovN(base, v, stride);
                Emit(Op::ArrAdd, arr, base, 0, strideOp);
                break;
            }
            default: Emit(Op::ArrClear, arr); break;
        }
        if (global) Emit(Op::StoreG, arr, 0, 0, static_cast<int32_t>(sema_.globals[static_cast<size_t>(rv.index)].slot));
        FreeTo(mark);
        return static_cast<uint16_t>(dst >= 0 ? dst : 0);
    }

    // option.Value / result.Value / result.Error (faults when absent) and option.ValueOr(fallback).
    // e.builtin: 1 payload present when the tag is set (Option value, Result value), 2 present when it is clear (Result error).
    // match (v) { ... } as an expression: the arms were checked as a statement `match`; each arm ends in an SK::Yield that
    // stores its value in the result registers and then leaves through the match's normal exit.
    uint16_t GenMatchExpr(Expr& e, int dst) {
        const uint32_t n = Slots(e.type);
        const uint32_t mark = next_;
        const uint16_t d = TargetN(dst, n);
        const uint32_t keep = next_;
        yieldDst_.push_back(d);
        GenStmt(*e.match);
        yieldDst_.pop_back();
        if (dst >= 0) { FreeTo(mark); return static_cast<uint16_t>(dst); }
        FreeTo(keep);
        return d;
    }

    void EmitReturnTail() {
        if (outTotal_ > 0) { EmitOutCopies(); Emit(Op::RetN, retReg_, ResultSlots(fs_->ret) + outTotal_); }
        else if (hasRetReg_ && IsStructT(fs_->ret)) Emit(Op::RetN, retReg_, Slots(fs_->ret));
        else if (hasRetReg_) Emit(Op::Ret, retReg_);
        else Emit(Op::RetV);
    }

    // value?  (Option / Result): on None / Error build the same kind of value in the return register and return;
    // otherwise the expression's value is the payload.
    uint16_t GenTry(Expr& e, int dst) {
        const uint32_t pn = e.type == tid::Void ? 0u : Slots(e.type);
        const uint32_t mark = next_;
        const uint16_t d = pn ? TargetN(dst, pn) : static_cast<uint16_t>(0);
        const uint32_t keep = next_;
        uint16_t val;
        if (e.a->kind == EK::Ident && e.a->ref == Ref::Local) val = localReg_[static_cast<size_t>(e.a->index)];
        else val = GenExpr(*e.a, -1);
        loc_ = e.loc;
        Label ok;
        Jump(Op::JmpT, val, 0, ok);   // slot 0 is the $has / $ok tag
        {
            std::vector<StructLeaf> leaves;
            m_.types.Leaves(fs_->ret, leaves);
            for (const auto& leaf : leaves) EmitZero(retReg_ + leaf.slot, leaf.type);   // None / the error state: tag false, payloads zero
            if (TD(e.a->type).fields[0].name == "$ok") {                                 // Result: carry the error across
                uint32_t from = 0, to = 0, n = 0;
                for (const auto& f : TD(e.a->type).fields) if (f.name == "$error") { from = f.slot; n = Slots(f.type); }
                for (const auto& f : TD(fs_->ret).fields) if (f.name == "$error") to = f.slot;
                MovN(static_cast<uint32_t>(retReg_) + to, static_cast<uint32_t>(val) + from, n);
            }
            EmitDefers(0);
            EmitReturnTail();
        }
        Bind(ok);
        if (pn) MovN(d, static_cast<uint32_t>(val) + static_cast<uint32_t>(e.index), pn);
        if (dst >= 0 || pn == 0) { FreeTo(mark); return pn ? static_cast<uint16_t>(dst) : static_cast<uint16_t>(0); }
        FreeTo(keep);
        return d;
    }

    uint16_t GenVariantGet(Expr& e, int dst) {
        const uint32_t pn = Slots(e.type);
        uint32_t mark = next_;
        uint16_t d = TargetN(dst, pn);
        uint32_t keep = next_;
        uint16_t val;
        if (e.a->kind == EK::Ident && e.a->ref == Ref::Local) val = localReg_[static_cast<size_t>(e.a->index)];
        else val = GenExpr(*e.a, -1);
        loc_ = e.loc;
        const bool needTag = e.builtin == 1;
        Label present, end;
        if (e.builtin == 3) {   // RaceResult.ItemN: only the winning branch has a value
            uint16_t k = Alloc();
            Emit(Op::LoadI, k, 0, 0, static_cast<int32_t>(e.constValue));
            Jump(Fam(Op::JEq_I8, tid::I32), val, k, present);
            Emit(Op::Trap, 0, 0, 0, StrConst("race branch " + std::to_string(e.constValue) + " did not finish first"));
            Bind(present);
            MovN(d, static_cast<uint32_t>(val) + static_cast<uint32_t>(e.index), pn);
            if (dst >= 0) { FreeTo(mark); return static_cast<uint16_t>(dst); }
            FreeTo(keep);
            return d;
        }
        if (!e.args.empty()) {   // ValueOr: the fallback is evaluated only when the value is absent
            Label absent;
            Jump(needTag ? Op::JmpF : Op::JmpT, val, 0, absent);
            MovN(d, static_cast<uint32_t>(val) + static_cast<uint32_t>(e.index), pn);
            Jump(Op::Jmp, 0, 0, end);
            Bind(absent);
            uint32_t m2 = next_;
            uint16_t v = GenExpr(*e.args[0], d);
            if (v != d) MovN(d, v, pn);
            FreeTo(m2);
            Bind(end);
        } else {
            Jump(needTag ? Op::JmpT : Op::JmpF, val, 0, present);
            const bool isOption = TD(e.a->type).fields[0].name == "$has";
            Emit(Op::Trap, 0, 0, 0, StrConst(isOption ? "Option has no value" : needTag ? "Result is an error, not a value" : "Result is a value, not an error"));
            Bind(present);
            MovN(d, static_cast<uint32_t>(val) + static_cast<uint32_t>(e.index), pn);
        }
        if (dst >= 0) { FreeTo(mark); return static_cast<uint16_t>(dst); }
        FreeTo(keep);
        return d;
    }

    uint16_t GenCall(Expr& e, int dst) {
        if (e.ref == Ref::VariantGet) return GenVariantGet(e, dst);
        if (e.ref == Ref::TaskCancel) {   // task.Cancel(): CancelAll over a group of one with an index that never matches
            const uint32_t mk = next_;
            const uint16_t t = GenExpr(*e.a, -1);
            const uint16_t keep = Alloc();
            LoadBits(keep, static_cast<uint64_t>(-1), false);
            Emit(Op::CancelAll, t, 1, keep);
            FreeTo(mk);
            return 0;
        }
        if (e.ref == Ref::SpanMethod && e.builtin >= 10) return GenSpanBulk(e);
        if (e.ref == Ref::SpanMethod || (e.ref == Ref::ArrayMethod && e.builtin == 7)) return GenSlice(e, dst);
        if (e.ref == Ref::ArrayMethod) return GenArrayMethod(e, dst);
        if (e.ref == Ref::StructCtor) return GenStructCtor(e, dst);
        uint32_t mark = next_;
        uint32_t rn = (e.type != tid::Error && e.type != tid::Void) ? Slots(e.type) : 1u;   // a native result may be several slots (Option / Result)
        const FuncSym* callee = e.ref == Ref::Function ? &sema_.funcs[static_cast<size_t>(e.index)] : nullptr;
        std::vector<uint32_t> outOffs;
        const uint32_t outTotal = callee ? OutLayout(*callee, outOffs) : 0;
        const uint32_t resN = ResultSlots(e.type);
        uint16_t base = GenArgs(e.args, std::max<uint32_t>(rn, resN + outTotal), true);
        loc_ = e.loc;
        if (e.ref == Ref::Native) Emit(Op::CallN, base, 0, 0, e.index);
        else Emit(Op::Call, base, 0, 0, e.index);
        if (outTotal > 0) {   // copy-out: hand the final value of every `T&` argument back to its variable
            for (size_t i = 0; i < e.args.size(); ++i)
                if (callee->paramRef[i] == 2) StoreToLvalue(*e.args[i], static_cast<uint16_t>(base + resN + outOffs[i]), Slots(e.args[i]->type));
        }
        next_ = static_cast<uint32_t>(base) + std::max<uint32_t>(rn, 1);
        if (dst >= 0) { uint16_t r = PlaceN(base, dst, rn); FreeTo(mark); return r; }
        return base;
    }

    // detached: nobody keeps the handle (`branch`), so the finished child is dropped by the scheduler (Spawn c = 1)
    uint16_t GenSpawn(Expr& e, int dst, bool detached = false) {
        uint16_t d = Target(dst);
        uint32_t mark = next_;
        uint16_t base = GenArgs(e.a->args);
        loc_ = e.loc;
        if (e.a->ref == Ref::Native) Emit(Op::StartNative, d, base, detached ? 1u : 0u, e.a->index);   // an async native operation
        else Emit(Op::Spawn, d, base, detached ? 1u : 0u, e.a->index);
        FreeTo(mark);
        return d;
    }

    std::vector<FrameField> LiveFields() const {
        std::vector<FrameField> out;
        for (const Scope& sc : scopes_) {
            for (int32_t id : sc.locals) {
                const LocalSym& ls = fs_->locals[static_cast<size_t>(id)];
                std::string baseId = ls.isParam ? "param:" + ls.name : "local:" + ls.name + "#" + std::to_string(ls.shadow);
                std::vector<StructLeaf> leaves;
                m_.types.Leaves(ls.type, leaves);
                for (const auto& leaf : leaves) {
                    FrameField f;
                    f.reg = static_cast<uint16_t>(localReg_[static_cast<size_t>(id)] + leaf.slot);
                    f.type = leaf.type;
                    f.id = LeafId(baseId, leaf.path);
                    out.push_back(std::move(f));
                }
            }
        }
        return out;
    }

    // sync { A(); B(); }, race { A(); B(); }, rush { A(); B(); } and branch { A(); B(); }
    // branch: spawn every child detached and continue (no handles are kept, nothing suspends).
    // rush: like race, but the other children are not cancelled; they stay children of this coroutine.
    // The children are spawned into hidden locals (so that snapshots keep the handles and the values collected so far).
    // sync: await every child in order (they all run concurrently), then build the tuple of the non-void results.
    // race: AwaitAny (first finished in source order), cancel the others, fetch the winner's value (faults if it faulted).
    uint16_t GenGroup(Expr& e, int dst) {
        const size_t n = e.args.size();
        if (e.name == "branch") {
            const uint32_t bmark = next_;
            const uint16_t h = Alloc();
            for (size_t i = 0; i < n; ++i) {
                loc_ = e.args[i]->loc;
                uint16_t r = GenSpawn(*e.args[i], h, true);
                (void)r;
            }
            FreeTo(bmark);
            return 0;
        }
        const bool isRace = e.name == "race" || e.name == "rush";
        const bool cancelsLosers = e.name == "race";
        std::vector<TypeId> ch(n);
        for (size_t i = 0; i < n; ++i) ch[i] = TD(e.args[i]->type).elem;
        const uint32_t rn = e.type == tid::Void ? 0u : Slots(e.type);
        const uint32_t mark = next_;
        uint16_t res = rn ? TargetN(dst, rn) : static_cast<uint16_t>(0);
        const uint32_t keep = next_;
        std::vector<int32_t> hidden;
        size_t li = 0;
        auto reg = [&](uint16_t r) { int32_t id = e.locals[li++]; localReg_[static_cast<size_t>(id)] = r; scopes_.back().locals.push_back(id); hidden.push_back(id); };
        const uint16_t h0 = Alloc(static_cast<uint32_t>(n));
        for (size_t i = 0; i < n; ++i) reg(static_cast<uint16_t>(h0 + i));
        uint16_t wReg = 0;
        if (isRace) { wReg = Alloc(); reg(wReg); }
        std::vector<uint16_t> vReg(n, 0);
        for (size_t i = 0; i < n; ++i) {
            if (ch[i] == tid::Void) continue;
            vReg[i] = Alloc(Slots(ch[i]));
            reg(vReg[i]);
            std::vector<StructLeaf> leaves;
            m_.types.Leaves(ch[i], leaves);
            for (const auto& leaf : leaves) EmitZero(vReg[i] + leaf.slot, leaf.type);   // a branch that does not win keeps the zero value
        }
        for (size_t i = 0; i < n; ++i) {
            loc_ = e.args[i]->loc;
            uint16_t r = GenSpawn(*e.args[i], h0 + static_cast<int>(i));
            if (r != h0 + i) Emit(Op::Mov, static_cast<uint32_t>(h0 + i), r);
        }
        bool first = true;
        auto addResume = [&](const std::string& key, WaitKind wk, TypeId resultType, bool hasDst, uint16_t dstReg) {
            ResumePoint rp;
            if (first && !e.str.empty()) { rp.id = "checkpoint(" + e.str + ")"; rp.explicitLabel = true; }
            else rp.id = key + ":" + std::to_string(resumeCounters_[key]++);
            first = false;
            rp.live = LiveFields();
            rp.wait = wk;
            rp.resultType = resultType;
            rp.hasDst = hasDst;
            rp.dst = dstReg;
            fi_.resumes.push_back(std::move(rp));
            return static_cast<uint32_t>(fi_.resumes.size() - 1);
        };
        loc_ = e.loc;
        if (!isRace) {
            for (size_t i = 0; i < n; ++i) {
                uint32_t idx = addResume("sync.task", WaitKind::Task, ch[i], ch[i] != tid::Void, vReg[i]);
                Emit(Op::AwaitTask, ch[i] != tid::Void ? vReg[i] : 0, static_cast<uint32_t>(h0 + i), idx);
                fi_.resumes[idx].pc = Pc();
            }
            if (rn > 0) {
                const TypeDesc& td = TD(e.type);
                // one value: the value itself; several: the tuple
                if (td.kind == TypeKind::Struct && td.fields.size() >= 2 && td.fields[0].name == "$0") {
                    size_t j = 0;
                    for (size_t i = 0; i < n; ++i) {
                        if (ch[i] == tid::Void) continue;
                        MovN(static_cast<uint32_t>(res) + td.fields[j].slot, vReg[i], Slots(ch[i]));
                        ++j;
                    }
                } else {
                    for (size_t i = 0; i < n; ++i) if (ch[i] != tid::Void) MovN(res, vReg[i], Slots(ch[i]));
                }
            }
        } else {
            uint32_t idx = addResume("race.any", WaitKind::Any, tid::I32, true, wReg);
            fi_.resumes[idx].anyBase = h0;
            fi_.resumes[idx].anyCount = static_cast<uint16_t>(n);
            Emit(Op::AwaitAny, wReg, h0, idx, static_cast<int32_t>(n));
            fi_.resumes[idx].pc = Pc();
            if (cancelsLosers) Emit(Op::CancelAll, h0, static_cast<uint32_t>(n), wReg);
            for (size_t i = 0; i < n; ++i) {
                Label skip;
                uint32_t m2 = next_;
                uint16_t k = Alloc();
                Emit(Op::LoadI, k, 0, 0, static_cast<int32_t>(i));
                Jump(Fam(Op::JNe_I8, tid::I32), wReg, k, skip);
                uint32_t idx2 = addResume("race.take", WaitKind::Task, ch[i], ch[i] != tid::Void, vReg[i]);
                Emit(Op::AwaitTask, ch[i] != tid::Void ? vReg[i] : 0, static_cast<uint32_t>(h0 + i), idx2);
                fi_.resumes[idx2].pc = Pc();
                Bind(skip);
                FreeTo(m2);
            }
            const TypeDesc& td = TD(e.type);
            Emit(Op::Mov, res, wReg);
            size_t j = 1;
            for (size_t i = 0; i < n; ++i) {
                if (ch[i] == tid::Void) continue;
                MovN(static_cast<uint32_t>(res) + td.fields[j].slot, vReg[i], Slots(ch[i]));
                ++j;
            }
        }
        auto& locs = scopes_.back().locals;
        for (int32_t id : hidden) locs.erase(std::remove(locs.begin(), locs.end(), id), locs.end());
        (void)keep;
        if (dst >= 0 || rn == 0) { FreeTo(mark); return rn ? static_cast<uint16_t>(dst) : static_cast<uint16_t>(0); }
        next_ = static_cast<uint32_t>(res) + rn;
        return res;
    }

    uint16_t GenAwait(Expr& aw, int dst) {
        ResumePoint rp;
        std::string key;
        switch (aw.awaitKind) {
            case 1: key = "wait.seconds:"; break;
            case 2: key = "wait.frames:"; break;
            case 3: key = "await.task:"; break;
            case 5: key = "await.native:" + sema_.natives[static_cast<size_t>(aw.a->index)].signature; break;
            default: key = "await.call:" + sema_.funcs[static_cast<size_t>(aw.a->index)].stableId; break;
        }
        if (!aw.name.empty()) { rp.id = "checkpoint(" + aw.name + ")"; rp.explicitLabel = true; }
        else { rp.id = key + ":" + std::to_string(resumeCounters_[key]++); }
        rp.live = LiveFields();
        rp.resultType = aw.type;
        uint32_t idx = static_cast<uint32_t>(fi_.resumes.size());
        uint16_t result = 0;
        uint32_t mark = next_;
        switch (aw.awaitKind) {
            case 1: case 2: {
                uint16_t r = GenExpr(*aw.a->args[0], -1);
                FreeTo(mark);
                loc_ = aw.loc;
                rp.wait = aw.awaitKind == 1 ? WaitKind::Timer : WaitKind::Frames;
                fi_.resumes.push_back(rp);
                Emit(aw.awaitKind == 1 ? Op::AwaitTime : Op::AwaitFrames, 0, r, idx);
                break;
            }
            case 3: {
                const uint32_t an = aw.type == tid::Void ? 1u : Slots(aw.type);
                uint16_t d = an > 1 ? TargetN(dst, an) : Target(dst);
                uint16_t r = GenExpr(*aw.a, -1);
                uint32_t keep = static_cast<uint32_t>(d) + 1;
                (void)keep;
                loc_ = aw.loc;
                rp.wait = WaitKind::Task;
                rp.hasDst = aw.type != tid::Void;
                rp.dst = d;
                fi_.resumes.push_back(rp);
                Emit(Op::AwaitTask, d, r, idx);
                result = d;
                FreeTo(std::max<uint32_t>(mark, static_cast<uint32_t>(d) + (dst < 0 ? an : 0u)));
                break;
            }
            case 5: {   // async native: start the operation (detached child), then wait for its task like any other task
                uint16_t d = Target(dst);   // async native results are single-slot
                const uint32_t afterD = next_;
                const uint16_t h = Alloc();
                const uint16_t base = GenArgs(aw.a->args);
                loc_ = aw.loc;
                Emit(Op::StartNative, h, base, 1, aw.a->index);
                rp.wait = WaitKind::Task;
                rp.hasDst = aw.type != tid::Void;
                rp.dst = d;
                fi_.resumes.push_back(rp);
                Emit(Op::AwaitTask, d, h, idx);
                result = d;
                FreeTo(afterD);
                break;
            }
            default: {
                const uint32_t an = aw.type == tid::Void ? 1u : Slots(aw.type);
                uint16_t d = an > 1 ? TargetN(dst, an) : Target(dst);
                uint32_t afterD = next_;
                uint16_t base = GenArgs(aw.a->args);
                loc_ = aw.loc;
                rp.wait = WaitKind::Task;
                rp.hasDst = aw.type != tid::Void;
                rp.dst = d;
                fi_.resumes.push_back(rp);
                Emit(Op::AwaitCall, d, base, idx, aw.a->index);
                result = d;
                FreeTo(afterD);
                break;
            }
        }
        fi_.resumes[idx].pc = Pc();
        return result;
    }
};

}  // namespace

bool GenerateModule(Unit& unit, SemaOut& sema, const CompileOptions& options, const PPResult& pp,
                    DiagSink& sink, Module& out) {
    ModuleGen g(unit, sema, options, pp, sink, out);
    return g.Run();
}

}  // namespace detail
}  // namespace rscript
