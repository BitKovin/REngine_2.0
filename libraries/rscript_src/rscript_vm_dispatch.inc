// rscript_vm_dispatch.inc - the dispatch macros of the interpreter loop (see rscript_vm_loop.inc). The includer defines RS_VM_STEP.
#undef OP
#undef DISPATCH
#undef NEXT
#undef JUMP_DISPATCH
#undef RS_IN
#undef RS_LOOP_THREADED
#if RS_THREADED && !RS_VM_STEP
#define RS_LOOP_THREADED 1
#define OP(NAME) L_##NAME:
#define DISPATCH() do { RS_COUNT_OP(ip->op); goto *kTable[ip->op]; } while (0)
#define NEXT() do { ++ip; DISPATCH(); } while (0)
#define JUMP_DISPATCH() DISPATCH()
#define RS_IN (*ip)
#else
#define RS_LOOP_THREADED 0
#define OP(NAME) case Op::NAME:
#if RS_VM_STEP
// single step: every handler ends the function after its instruction (jumps, calls and returns are never stepped)
#define NEXT() do { ++ip; goto step_done; } while (0)
#define JUMP_DISPATCH() goto step_done
#else
#define NEXT() break
#define JUMP_DISPATCH() continue
#endif
#define RS_IN in
#endif
