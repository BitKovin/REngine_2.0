// rscript_vm_loop.inc - the interpreter loop. Included twice by rscript_vm.cpp:
//   RS_VM_STEP 0: Interpret, the interpreter proper;
//   RS_VM_STEP 1: StepInstruction, the same handlers compiled to execute ONE instruction (Native AOT code calls it for the operations it does
//                 not translate, so their semantics are the interpreter's own and cannot drift).
// Not a standalone file.
#if RS_LOOP_THREADED
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"   // taking label addresses is a GNU extension
#define in (*ip)                              // handlers read the current instruction through `in`
#endif
#if RS_VM_STEP
// Executes exactly one instruction of the top frame at `stepPc` and returns: Completed = it ran and the next instruction is stepPc + 1 (never
// used for jumps, calls and returns, which native code does itself); Suspended / Faulted / NeedsOwner as in RunContext. The scratch state of
// the handlers lives in `env` so that native code pays no set-up per instruction.
RunStatus StepInstruction(aot::Env& env, uint32_t stepPc) {
    Instance& inst = env.inst;
    Instance::Impl& im = env.im;
    const Module& M = env.M;
    ExecContext& ctx = env.ctx;
    const bool worker = env.worker;
    const uint32_t stopDepth = 0;
    const Instr* const code = M.code.data();
    const FunctionInfo* const funcs = M.functions.data();
    Slot* const G = env.G;
    NativeCall& call = env.call;
    int64_t fuel = ctx.fuel;
    Frame* fr = &ctx.frames.back();
    const Instr* ip = code + stepPc;
#define PC() static_cast<uint32_t>(ip - code)
    Slot* R = ctx.stack.data() + fr->base;
    FaultKind& fkind = env.fkind;
    fkind = FaultKind::None;
    std::string& fmsg = env.fmsg;
    std::string& err = env.err;
    std::string& joined = env.joined;
    (void)inst; (void)funcs;
#else
RunStatus Interpret(Instance& inst, ExecContext& ctx, bool worker, uint32_t stopDepth) {
    Instance::Impl& im = *inst.GetImpl();
    const Module& M = *im.module;
    const Instr* const code = M.code.data();
    const FunctionInfo* const funcs = M.functions.data();
    Slot* const G = im.globals.data();
    ActiveScope ctxScope(im, &ctx, !worker);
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
#endif

    // BEGIN DISPATCH
#if RS_LOOP_THREADED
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
                uint64_t len = ab ? ab->length : 0;
                uint64_t ix = R[RS_IN.c].U();
                if (ix >= len) FAULT(FaultKind::IndexOutOfRange, "array index " + std::to_string(R[RS_IN.c].I()) + " is out of range (length " + std::to_string(len) + ")");
                R[RS_IN.a] = Slot::FromU(ix * static_cast<uint32_t>(RS_IN.imm));
                NEXT();
            }
            OP(ArrLd) OP(ArrSt) {
                if (worker) NEEDS_OWNER();
                detail::ArrayBuf* ab = im.ArrGet(R[RS_IN.b]);
                uint64_t pos = R[RS_IN.c].U() + static_cast<uint64_t>(RS_IN.imm);
                if (!ab || R[RS_IN.c].U() > 0xFFFFFFFFull || RS_IN.imm < 0 || pos >= ab->Slots()) FAULT(FaultKind::InvalidState, "invalid dynamic array access");
                const size_t el = static_cast<size_t>(pos / ab->stride);
                const uint32_t field = static_cast<uint32_t>(pos % ab->stride);
                if (static_cast<Op>(RS_IN.op) == Op::ArrLd) R[RS_IN.a] = ab->Get(el, field);
                else ab->Set(el, field, R[RS_IN.a]);
                NEXT();
            }
            OP(ArrGet) OP(ArrPut) {
                if (worker) NEEDS_OWNER();
                detail::ArrayBuf* ab = im.ArrGet(R[RS_IN.b]);
                uint64_t ix = R[RS_IN.c].U();
                if (!ab || ab->stride != 1 || ix >= ab->length) {
                    uint64_t len = ab ? ab->length : 0;
                    if (ab && ab->stride != 1) FAULT(FaultKind::InvalidState, "array element size mismatch");
                    if (!ab && R[RS_IN.b].bits != 0) FAULT(FaultKind::InvalidState, "invalid dynamic array handle");
                    FAULT(FaultKind::IndexOutOfRange, "array index " + std::to_string(R[RS_IN.c].I()) + " is out of range (length " + std::to_string(len) + ")");
                }
                if (static_cast<Op>(RS_IN.op) == Op::ArrGet) R[RS_IN.a] = ab->Get(static_cast<size_t>(ix), 0);
                else ab->Set(static_cast<size_t>(ix), 0, R[RS_IN.a]);
                NEXT();
            }
            OP(ArrLdF) OP(ArrStF) {
                if (worker) NEEDS_OWNER();
                detail::ArrayBuf* ab = im.ArrGet(R[RS_IN.b]);
                const uint32_t stride = static_cast<uint32_t>(RS_IN.imm) >> 16;
                const uint64_t ix = R[RS_IN.c].U();
                if (!ab || ab->stride != stride || ix >= ab->length) {
                    if (ab && ab->stride != stride) FAULT(FaultKind::InvalidState, "array element size mismatch");
                    if (!ab && R[RS_IN.b].bits != 0) FAULT(FaultKind::InvalidState, "invalid dynamic array handle");
                    uint64_t len = ab ? ab->length : 0;
                    FAULT(FaultKind::IndexOutOfRange, "array index " + std::to_string(R[RS_IN.c].I()) + " is out of range (length " + std::to_string(len) + ")");
                }
                const uint32_t field = static_cast<uint32_t>(RS_IN.imm) & 0xFFFFu;
                if (static_cast<Op>(RS_IN.op) == Op::ArrLdF) R[RS_IN.a] = ab->Get(static_cast<size_t>(ix), field);
                else ab->Set(static_cast<size_t>(ix), field, R[RS_IN.a]);
                NEXT();
            }
            OP(ArrLdN) OP(ArrStN) {
                if (worker) NEEDS_OWNER();
                detail::ArrayBuf* ab = im.ArrGet(R[RS_IN.b]);
                const uint32_t stride = static_cast<uint32_t>(RS_IN.imm);
                const uint64_t ix = R[RS_IN.c].U();
                if (!ab || ab->stride != stride || ix >= ab->length) {
                    if (ab && ab->stride != stride) FAULT(FaultKind::InvalidState, "array element size mismatch");
                    if (!ab && R[RS_IN.b].bits != 0) FAULT(FaultKind::InvalidState, "invalid dynamic array handle");
                    uint64_t len = ab ? ab->length : 0;
                    FAULT(FaultKind::IndexOutOfRange, "array index " + std::to_string(R[RS_IN.c].I()) + " is out of range (length " + std::to_string(len) + ")");
                }
                Slot* regs = &R[RS_IN.a];
                if (static_cast<Op>(RS_IN.op) == Op::ArrLdN) { for (uint32_t i = 0; i < stride; ++i) regs[i] = ab->Get(static_cast<size_t>(ix), i); }
                else { for (uint32_t i = 0; i < stride; ++i) ab->Set(static_cast<size_t>(ix), i, regs[i]); }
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
                    if (!ab || ab->stride != stride || first + len > ab->length)
                        FAULT(FaultKind::IndexOutOfRange, "the span is outside its array (the array was freed or shrunk)");
                    for (uint64_t e = 0; e < len; ++e)
                        for (uint32_t k = 0; k < stride; ++k) ab->Set(static_cast<size_t>(first + e), k, R[RS_IN.b + k]);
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
                    if (!sb || !db || sb->stride != stride || db->stride != stride || sfirst + slen > sb->length || dfirst + slen > db->length)
                        FAULT(FaultKind::IndexOutOfRange, "a span is outside its array (the array was freed or shrunk)");
                    detail::CopyElems(*db, static_cast<size_t>(dfirst), *sb, static_cast<size_t>(sfirst), static_cast<size_t>(slen));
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
                R[RS_IN.a] = Slot::FromU(ab ? ab->length : 0);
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
                const size_t n = ab->length;
                if (n == 0) { R[RS_IN.a] = Slot(); NEXT(); }
                Slot out;
                if (!im.ArrAlloc(ab->stride, n, out, err, ab->noStrings, ab->layout)) FAULT(FaultKind::OutOfMemory, err);
                detail::CopyElems(*im.ArrGet(out), 0, *im.ArrGet(src), 0, n);   // the heap may have moved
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
                    if (!im.ArrAlloc(stride, 0, out, err, noStr, detail::ArrLayoutOf(M, detail::ArrElemType(RS_IN.imm)))) FAULT(FaultKind::OutOfMemory, err);
                    R[RS_IN.a] = out;
                    ab = im.ArrGet(out);
                }
                if (ab->stride != stride) FAULT(FaultKind::InvalidState, "array element size mismatch");
                if (aop == Op::ArrAdd) {
                    const size_t at = ab->length;
                    if (!im.ArrGrow(*ab, at + 1, err)) FAULT(FaultKind::OutOfMemory, err);
                    ab = im.ArrGet(R[RS_IN.a]);
                    for (uint32_t i = 0; i < stride; ++i) ab->Set(at, i, R[RS_IN.b + i]);
                } else {
                    if (static_cast<uint64_t>(want) * stride > im.limits.maxArraySlots) FAULT(FaultKind::OutOfMemory, "dynamic array memory limit exceeded");
                    if (aop == Op::ArrReserve) ab->Reserve(static_cast<size_t>(want));
                    else if (!im.ArrGrow(*ab, static_cast<size_t>(want), err)) FAULT(FaultKind::OutOfMemory, err);
                }
                NEXT();
            }
            OP(ArrRemove) {
                if (worker) NEEDS_OWNER();
                detail::ArrayBuf* ab = im.ArrGet(R[RS_IN.a]);
                if (!ab && R[RS_IN.a].bits != 0) FAULT(FaultKind::InvalidState, "invalid dynamic array handle");
                uint64_t len = ab ? ab->length : 0;
                uint64_t ix = R[RS_IN.b].U();
                if (ix >= len) FAULT(FaultKind::IndexOutOfRange, "array index " + std::to_string(R[RS_IN.b].I()) + " is out of range (length " + std::to_string(len) + ")");
                ab->Erase(static_cast<size_t>(ix), 1);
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
                if (ab) { im.arraySlotsLive -= ab->Slots(); ab->length = 0; }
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
            OP(EqStr) R[RS_IN.a] = Slot::FromB(im.StrEqual(R[RS_IN.b], R[RS_IN.c])); NEXT();
            OP(NeStr) R[RS_IN.a] = Slot::FromB(!im.StrEqual(R[RS_IN.b], R[RS_IN.c])); NEXT();

            OP(Call) {
                if (--fuel < 0) { fuel = 0; FAULT(FaultKind::BudgetExceeded, "execution budget exceeded (runaway recursion?)"); }
                const FunctionInfo& callee = funcs[RS_IN.imm];
                if (ctx.frames.size() + ctx.depthBias >= im.limits.maxCallDepth) FAULT(FaultKind::CallDepth, "maximum call depth exceeded");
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
#if !RS_VM_STEP
                if (MayEnterNative(callee, ctx, worker)) {   // Native AOT callee: run it as C++, then continue here
                    aot::Env env{inst, im, M, ctx, G, worker, call, fkind, fmsg, err, joined, im.natives.data()};
                    ctx.fuel = fuel;
                    const RunStatus st = EnterNative(env, callee);
                    fuel = ctx.fuel;
                    if (st != RunStatus::Completed) return st;
                    fr = &ctx.frames.back();
                    ip = code + fr->pc;
                    R = ctx.stack.data() + fr->base;
                }
#endif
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
                if (ctx.frames.size() <= stopDepth) { if (ctx.frames.empty()) ctx.ret = v; ctx.fuel = fuel; return RunStatus::Completed; }
                fr = &ctx.frames.back();
                ip = code + fr->pc;
                R = ctx.stack.data() + fr->base;
                JUMP_DISPATCH();
            }
            OP(RetN) {
                // struct return: copy `b` slots from register a down to register 0 (a >= 0, ascending copy is safe)
                for (uint32_t i = 0; i < RS_IN.b; ++i) R[i] = R[RS_IN.a + i];
                ctx.frames.pop_back();
                if (ctx.frames.size() <= stopDepth) { if (ctx.frames.empty()) ctx.ret = R[0]; ctx.fuel = fuel; return RunStatus::Completed; }
                fr = &ctx.frames.back();
                ip = code + fr->pc;
                R = ctx.stack.data() + fr->base;
                JUMP_DISPATCH();
            }
            OP(RetV) {
                ctx.frames.pop_back();
                if (ctx.frames.size() <= stopDepth) { if (ctx.frames.empty()) ctx.ret = Slot(); ctx.fuel = fuel; return RunStatus::Completed; }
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
#if RS_LOOP_THREADED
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
#if RS_VM_STEP
step_done:
    fr->pc = PC();
    ctx.fuel = fuel;
    return RunStatus::Completed;
#endif
}
#if RS_LOOP_THREADED
#undef in
#pragma GCC diagnostic pop
#endif
