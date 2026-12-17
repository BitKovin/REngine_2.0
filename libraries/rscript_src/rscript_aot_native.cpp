// rscript_aot_native.cpp - Native AOT: one script function -> one C++ function.
//
// The generated function runs the function's activation from its first instruction (or from a resume point of a coroutine) until it
// returns, suspends, faults or hands the task back to the owner thread. Its frame, registers, fuel and faults are the interpreter's own
// (ExecContext), so snapshots, worker threads, the debugger's call stacks and mixing with interpreted code work unchanged.
//
//   * Arithmetic, comparisons, jumps, constants, globals, struct moves, fixed-array indexing, calls and returns are translated: each
//     operation is the interpreter's own handler text (the macros of rscript_aot_rt.h, or the handler copied verbatim), with the
//     operands as constants.
//   * Every other operation (strings, dynamic arrays, spans, host calls, spawn / await, ...) is executed by the interpreter's single-step
//     entry (aot::Step) on the spot, so its semantics are the interpreter's by construction.
//   * Functions with `defer` cleanups stay interpreted.
#include "../rscript_aot.h"

#include <cstdio>
#include <set>

namespace rscript::aot {

namespace {

enum class Kind { I8, I16, I32, I64, U8, U16, U32, U64, F32, F64, None };

const char* CppType(Kind k) {
    switch (k) {
        case Kind::I8: return "int8_t";   case Kind::I16: return "int16_t"; case Kind::I32: return "int32_t"; case Kind::I64: return "int64_t";
        case Kind::U8: return "uint8_t";  case Kind::U16: return "uint16_t"; case Kind::U32: return "uint32_t"; case Kind::U64: return "uint64_t";
        case Kind::F32: return "float";   case Kind::F64: return "double";
        default: return "";
    }
}
bool IsFloat(Kind k) { return k == Kind::F32 || k == Kind::F64; }
bool IsSigned(Kind k) { return k == Kind::I8 || k == Kind::I16 || k == Kind::I32 || k == Kind::I64; }

// "Add_I32" -> family "Add", kind I32; a name without a numeric suffix has Kind::None.
void Split(const std::string& name, std::string& family, Kind& kind) {
    static const struct { const char* suffix; Kind kind; } kSuffixes[] = {
        {"_I8", Kind::I8}, {"_I16", Kind::I16}, {"_I32", Kind::I32}, {"_I64", Kind::I64}, {"_U8", Kind::U8}, {"_U16", Kind::U16},
        {"_U32", Kind::U32}, {"_U64", Kind::U64}, {"_F32", Kind::F32}, {"_F64", Kind::F64}};
    for (const auto& s : kSuffixes) {
        const std::string suf = s.suffix;
        if (name.size() > suf.size() && name.compare(name.size() - suf.size(), suf.size(), suf) == 0) {
            family = name.substr(0, name.size() - suf.size());
            kind = s.kind;
            return;
        }
    }
    family = name;
    kind = Kind::None;
}

std::string N(uint32_t v) { return std::to_string(v); }
std::string S(int64_t v) { return std::to_string(v); }
std::string U64Hex(uint64_t v) { char b[32]; std::snprintf(b, sizeof b, "0x%016llxull", static_cast<unsigned long long>(v)); return b; }

std::string LineComment(std::string s) {
    for (char& c : s) if (c == '\r' || c == '\n' || c == '\0' || c == '\t') c = ' ';
    while (!s.empty() && (s.back() == '\\' || s.back() == ' ')) s.pop_back();   // a trailing backslash would splice the next line into the comment
    return s;
}

bool IsJumpFamily(const std::string& f) {
    static const char* const kJumps[] = {"Jmp", "JmpF", "JmpT", "JEq", "JNe", "JLt", "JLe", "JNLt", "JNLe", "IncJLt", "JEqK", "JNeK", "JLtKS", "JLeKS", "JGtKS", "JGeKS",
                                         "JLtKU", "JLeKU", "JGtKU", "JGeKU", "FJLtK", "FJLeK", "FJGtK", "FJGeK", "FJNLtK", "FJNLeK", "FJNGtK", "FJNGeK"};
    for (const char* j : kJumps) if (f == j) return true;
    return false;
}

// Operations that cannot run through aot::Step (control flow that the native body does itself, or cleanup blocks) and are not translated:
// a function containing one of them stays interpreted.
bool IsNeverStepped(const std::string& f) { return f == "DeferPush" || f == "DeferRun" || f == "DeferEnd"; }

// Handler texts copied from rscript_vm_loop.inc with `RS_IN` replaced by `in` (see the file header: same semantics by construction).
const char* VerbatimHandler(const std::string& f) {
    if (f == "IdxMul") return R"RSA(uint64_t ix = R[in.b].U();
if (ix >= static_cast<uint64_t>(static_cast<uint32_t>(in.imm)))
    FAULT(FaultKind::IndexOutOfRange, "array index " + std::to_string(R[in.b].I()) + " is out of range (length " + std::to_string(in.imm) + ")");
R[in.a] = Slot::FromU(ix * in.c);)RSA";
    if (f == "LdIdx") return R"RSA(uint64_t pos = static_cast<uint64_t>(in.b) + R[in.c].U() + static_cast<uint64_t>(in.imm);
if (R[in.c].U() > 0xFFFFFFFFull || static_cast<uint64_t>(R - ctx.stack.data()) + pos >= ctx.stack.size()) FAULT(FaultKind::InvalidBytecode, "array access outside the stack");
R[in.a] = R[pos];)RSA";
    if (f == "StIdx") return R"RSA(uint64_t pos = static_cast<uint64_t>(in.b) + R[in.c].U() + static_cast<uint64_t>(in.imm);
if (R[in.c].U() > 0xFFFFFFFFull || static_cast<uint64_t>(R - ctx.stack.data()) + pos >= ctx.stack.size()) FAULT(FaultKind::InvalidBytecode, "array access outside the stack");
R[pos] = R[in.a];)RSA";
    if (f == "LdGIdx") return R"RSA(if (worker) NEEDS_OWNER();
uint64_t pos = static_cast<uint64_t>(in.imm) + R[in.c].U();
if (R[in.c].U() > 0xFFFFFFFFull || pos >= im.globals.size()) FAULT(FaultKind::InvalidBytecode, "array access outside the globals");
R[in.a] = G[pos];)RSA";
    if (f == "StGIdx") return R"RSA(if (worker) NEEDS_OWNER();
uint64_t pos = static_cast<uint64_t>(in.imm) + R[in.c].U();
if (R[in.c].U() > 0xFFFFFFFFull || pos >= im.globals.size()) FAULT(FaultKind::InvalidBytecode, "array access outside the globals");
G[pos] = R[in.a];)RSA";
    if (f == "LdGA" || f == "StGA") return R"RSA(if (worker) NEEDS_OWNER();
const uint64_t ix = R[in.c].U();
if (ix >= in.b) FAULT(FaultKind::IndexOutOfRange, "array index " + std::to_string(R[in.c].I()) + " is out of range (length " + std::to_string(in.b) + ")");
const uint64_t pos = static_cast<uint64_t>(in.imm) + ix;
if (pos >= im.globals.size()) FAULT(FaultKind::InvalidBytecode, "array access outside the globals");
if (static_cast<Op>(in.op) == Op::LdGA) R[in.a] = G[pos]; else G[pos] = R[in.a];)RSA";
    if (f == "LdRA" || f == "StRA") return R"RSA(const uint64_t ix = R[in.c].U();
const uint32_t count = static_cast<uint32_t>(in.imm) & 0xFFFFu;
if (ix >= count) FAULT(FaultKind::IndexOutOfRange, "array index " + std::to_string(R[in.c].I()) + " is out of range (length " + std::to_string(count) + ")");
const uint64_t pos = static_cast<uint64_t>(in.b) + (static_cast<uint32_t>(in.imm) >> 16) + ix;
if (static_cast<uint64_t>(R - ctx.stack.data()) + pos >= ctx.stack.size()) FAULT(FaultKind::InvalidBytecode, "array access outside the stack");
if (static_cast<Op>(in.op) == Op::LdRA) R[in.a] = R[pos]; else R[pos] = R[in.a];)RSA";
    if (f == "Cvt") return R"RSA(TypeId s = static_cast<uint32_t>(in.imm) >> 8, d = static_cast<uint32_t>(in.imm) & 0xFFu;
Slot out;
if (!::rscript::detail::Convert(s, d, R[in.b], out)) FAULT(FaultKind::InvalidConversion, "value is not representable as " + M.types.Name(d));
R[in.a] = out;)RSA";
    if (f == "Trap") return R"RSA(FAULT(FaultKind::Trap, M.strings[static_cast<size_t>(in.imm)]);)RSA";
    return nullptr;
}

class FunctionEmitter {
public:
    FunctionEmitter(const GenerateInput& gi, uint32_t fnIndex, const std::vector<std::string>& rootLines, std::set<uint32_t>& labels,
                    const std::set<uint32_t>& nativeFns, const std::string& symbolPrefix)
        : gi_(gi), M_(*gi.module), fnIndex_(fnIndex), fi_(M_.functions[fnIndex]), rootLines_(rootLines), labels_(labels), nativeFns_(nativeFns), prefix_(symbolPrefix) {}

    // Returns false when the function must stay interpreted.
    bool Eligible() {
        if (!fi_.cleanups.empty()) return false;
        if (fi_.codeEnd <= fi_.codeStart || fi_.codeEnd > M_.code.size()) return false;
        for (uint32_t pc = fi_.codeStart; pc < fi_.codeEnd; ++pc) {
            const Instr& i = M_.code[pc];
            if (i.op >= static_cast<uint16_t>(Op::OpCount)) return false;
            std::string fam;
            Kind k;
            Split(OpName(static_cast<Op>(i.op)), fam, k);
            if (IsNeverStepped(fam)) return false;
            if (IsJumpFamily(fam)) {
                const uint32_t t = static_cast<uint32_t>(i.imm);
                if (t < fi_.codeStart || t >= fi_.codeEnd) return false;
                labels_.insert(t);
            }
        }
        for (const ResumePoint& r : fi_.resumes) {
            if (r.pc < fi_.codeStart || r.pc >= fi_.codeEnd) return false;
            labels_.insert(r.pc);
        }
        return true;
    }

    std::string Emit(const std::string& symbol, GenerateStats& st) {
        std::string o;
        o += "// ---- function " + std::to_string(fnIndex_) + ": " + LineComment(fi_.name) + "  (" + std::to_string(fi_.codeEnd - fi_.codeStart) + " instructions)\n";
        o += "RunStatus " + symbol + "(::rscript::aot::Env& e) {\n";
        o += "    ::rscript::detail::ExecContext& ctx = e.ctx;\n";
        o += "    [[maybe_unused]] auto& im = e.im;\n";
        o += "    [[maybe_unused]] const Module& M = e.M;\n";
        o += "    [[maybe_unused]] Slot* const G = e.G;\n";
        o += "    [[maybe_unused]] const bool worker = e.worker;\n";
        o += "    const uint32_t rsa_base = ctx.frames.back().base;\n";
        o += "    Slot* R = ctx.stack.data() + rsa_base;\n";
        if (!fi_.resumes.empty()) {   // a coroutine continues at one of its resume points
            o += "    switch (ctx.frames.back().pc) {\n";
            for (const ResumePoint& r : fi_.resumes) o += "        case " + N(r.pc) + ": goto L" + N(r.pc) + ";   // resume point '" + LineComment(r.id) + "'\n";
            o += "        default: break;   // the start of the function\n";
            o += "    }\n";
        }
        uint32_t lastLine = 0xFFFFFFFFu;
        uint16_t lastFile = 0xFFFFu;
        for (uint32_t pc = fi_.codeStart; pc < fi_.codeEnd; ++pc) {
            const Instr& in = M_.code[pc];
            // the script line this instruction comes from
            if (pc < M_.dbgLine.size()) {
                const uint32_t line = M_.dbgLine[pc];
                const uint16_t file = pc < M_.dbgFile.size() ? M_.dbgFile[pc] : 0;
                if (line && (line != lastLine || file != lastFile)) {
                    lastLine = line;
                    lastFile = file;
                    const std::string& path = file < M_.files.size() ? M_.files[file] : std::string();
                    if (path == gi_.rootPath && line >= 1 && line <= rootLines_.size())
                        o += "    // script " + std::to_string(line) + " | " + LineComment(rootLines_[line - 1]) + "\n";
                    else
                        o += "    // " + LineComment(path) + ":" + std::to_string(line) + "\n";
                }
            }
            const std::string name = OpName(static_cast<Op>(in.op));
            if (labels_.count(pc)) o += "L" + N(pc) + ":\n";
            std::string code;
            bool native = Translate(in, pc, name, code);
            o += "    // [" + N(pc) + "] " + name + " a=" + N(in.a) + " b=" + N(in.b) + " c=" + N(in.c) + " imm=" + S(in.imm) + "\n";
            if (!native) {
                code = "{ const RunStatus st_ = ::rscript::aot::Step(e, " + N(pc) + "); if (st_ != RunStatus::Completed) return st_; R = ctx.stack.data() + rsa_base; }";
                ++st.steppedInstructions;
            } else {
                ++st.nativeInstructions;
            }
            if (!code.empty()) o += "    " + code + "\n";
        }
        o += "    return ::rscript::aot::Fault(e, " + N(fi_.codeEnd - 1) + ", FaultKind::InvalidBytecode, \"native body ran past the end of its function\");\n";
        o += "}\n\n";
        return o;
    }

private:
    // The instruction constant that the shared handler macros read as `in`.
    std::string InDecl(const Instr& i) const {
        return "constexpr ::rscript::Instr in{" + N(i.op) + ", " + N(i.a) + ", " + N(i.b) + ", " + N(i.c) + ", " + S(i.imm) + "};";
    }
    std::string Wrap(const Instr& i, uint32_t pc, const std::string& body) const {
        return "{ constexpr uint32_t rsa_pc = " + N(pc) + "; " + InDecl(i) + " (void)in; " + body + " }";
    }
    // `goto` the target, charging a fuel tick on a backward jump (what TAKE_JUMP does).
    std::string Jump(uint32_t pc, int32_t target) const {
        std::string s;
        if (static_cast<uint32_t>(target) <= pc)
            s += "if (--ctx.fuel < 0) { ctx.fuel = 0; FAULT(FaultKind::BudgetExceeded, \"execution budget exceeded (possible infinite loop)\"); } ";
        return s + "goto L" + N(static_cast<uint32_t>(target)) + ";";
    }
    static std::string Rg(uint32_t n) { return "R[" + N(n) + "]"; }

    bool Translate(const Instr& i, uint32_t pc, const std::string& name, std::string& out) {
        std::string fam;
        Kind k;
        Split(name, fam, k);
        const std::string ty = CppType(k);
        const std::string a = Rg(i.a), b = Rg(i.b), c = Rg(i.c);
        auto wrap = [&](const std::string& body) { out = Wrap(i, pc, body); return true; };
        auto simple = [&](const std::string& body) { out = "{ " + body + " }"; return true; };
        auto cond = [&](const std::string& expr) { return wrap("if (" + expr + ") { " + Jump(pc, i.imm) + " }"); };
        auto acc = [&](Kind kk, const std::string& r) {   // the typed read of a register for comparisons
            return kk == Kind::F32 ? r + ".F32()" : kk == Kind::F64 ? r + ".F64()" : IsSigned(kk) ? r + ".I()" : r + ".U()";
        };

        if (fam == "Nop") { out = ""; return true; }
        if (fam == "Mov") return simple(a + " = " + b + ";");
        if (fam == "MovN") return simple("for (uint32_t i_ = 0; i_ < " + N(i.c) + "u; ++i_) R[" + N(i.a) + " + i_] = R[" + N(i.b) + " + i_];");
        if (fam == "VAdd" || fam == "VSub" || fam == "VMul" || fam == "VDiv") {
            const char* op = fam == "VAdd" ? "+" : fam == "VSub" ? "-" : fam == "VMul" ? "*" : "/";
            return simple("for (uint32_t i_ = 0; i_ < " + N(static_cast<uint32_t>(i.imm)) + "u; ++i_) R[" + N(i.a) + " + i_] = Slot::FromF32(R[" + N(i.b) + " + i_].F32() " + op + " R[" + N(i.c) + " + i_].F32());");
        }
        if (fam == "VAddK" || fam == "VSubK" || fam == "VMulK" || fam == "VDivK") {
            const char* op = fam == "VAddK" ? "+" : fam == "VSubK" ? "-" : fam == "VMulK" ? "*" : "/";
            return wrap("const float k_ = KF32(); for (uint32_t i_ = 0; i_ < " + N(i.c) + "u; ++i_) R[" + N(i.a) + " + i_] = Slot::FromF32(R[" + N(i.b) + " + i_].F32() " + op + " k_);");
        }
        if (fam == "LoadK") {
            if (static_cast<size_t>(i.imm) >= M_.constants.size()) return false;
            return simple(a + ".bits = " + U64Hex(M_.constants[static_cast<size_t>(i.imm)]) + ";");
        }
        if (fam == "LoadI") return simple(a + " = Slot::FromI(static_cast<int64_t>(" + S(i.imm) + "));");
        if (fam == "LoadStr") return simple(a + " = Slot::FromU(static_cast<uint64_t>(" + S(i.imm) + "));");
        if (fam == "LoadG") return wrap("if (worker) NEEDS_OWNER(); " + a + " = G[" + S(i.imm) + "];");
        if (fam == "StoreG") return wrap("if (worker) NEEDS_OWNER(); G[" + S(i.imm) + "] = " + a + ";");
        if (const char* v = VerbatimHandler(fam)) return wrap(std::string("\n") + v + "\n");

        // checked integer arithmetic: the interpreter's own macros
        if (k != Kind::None && !IsFloat(k)) {
            static const char* const kMacros[][2] = {{"Add", "DO_ADD"}, {"Sub", "DO_SUB"}, {"Mul", "DO_MUL"}, {"Div", "DO_DIV"}, {"Mod", "DO_MOD"}, {"Neg", "DO_NEG"},
                                                     {"BNot", "DO_BNOT"}, {"Shl", "DO_SHL"}, {"Shr", "DO_SHR"}, {"AddK", "DO_ADDK"}, {"MulK", "DO_MULK"},
                                                     {"DivK", "DO_DIVK"}, {"ModK", "DO_MODK"}};
            for (const auto& m : kMacros) if (fam == m[0]) return wrap(std::string(m[1]) + "(" + ty + ")");
            if (fam == "IncJLt") {
                return wrap("{ " + ty + " r_; if (IntOps<" + ty + ">::AddK(IntOps<" + ty + ">::Load(" + a + "), 1, r_)) FAULT(FaultKind::IntegerOverflow, \"integer overflow in loop counter\"); " +
                            a + " = IntOps<" + ty + ">::Store(r_); if (r_ < IntOps<" + ty + ">::Load(" + b + ")) { " + Jump(pc, i.imm) + " } }");
            }
        }
        if (k == Kind::F32 || k == Kind::F64) {
            const std::string from = k == Kind::F32 ? "Slot::FromF32" : "Slot::FromF64";
            const std::string get = k == Kind::F32 ? ".F32()" : ".F64()";
            if (fam == "Add") return simple(a + " = " + from + "(" + b + get + " + " + c + get + ");");
            if (fam == "Sub") return simple(a + " = " + from + "(" + b + get + " - " + c + get + ");");
            if (fam == "Mul") return simple(a + " = " + from + "(" + b + get + " * " + c + get + ");");
            if (fam == "Div") return simple(a + " = " + from + "(" + b + get + " / " + c + get + ");");
            if (fam == "Neg") return simple(a + " = " + from + "(-" + b + get + ");");
        }
        if (k != Kind::None && (fam == "Eq" || fam == "Ne" || fam == "Lt" || fam == "Le")) {
            const char* op = fam == "Eq" ? "==" : fam == "Ne" ? "!=" : fam == "Lt" ? "<" : "<=";
            if (fam == "Eq" || fam == "Ne") {
                if (IsFloat(k)) return simple(a + " = Slot::FromB(" + acc(k, b) + " " + op + " " + acc(k, c) + ");");
                return simple(a + " = Slot::FromB(" + b + ".bits " + op + " " + c + ".bits);");
            }
            return simple(a + " = Slot::FromB(" + acc(k, b) + " " + op + " " + acc(k, c) + ");");
        }
        if (k != Kind::None && (fam == "JEq" || fam == "JNe" || fam == "JLt" || fam == "JLe" || fam == "JNLt" || fam == "JNLe")) {
            const std::string x = (fam == "JEq" || fam == "JNe") && !IsFloat(k) ? a + ".bits" : acc(k, a);
            const std::string y = (fam == "JEq" || fam == "JNe") && !IsFloat(k) ? b + ".bits" : acc(k, b);
            std::string e;
            if (fam == "JEq") e = x + " == " + y;
            else if (fam == "JNe") e = x + " != " + y;
            else if (fam == "JLt") e = x + " < " + y;
            else if (fam == "JLe") e = x + " <= " + y;
            else if (fam == "JNLt") e = "!(" + x + " < " + y + ")";
            else e = "!(" + x + " <= " + y + ")";
            return cond(e);
        }
        if (fam == "Jmp") return wrap(Jump(pc, i.imm));
        if (fam == "JmpF") return cond("!" + a + ".B()");
        if (fam == "JmpT") return cond(a + ".B()");
        if (fam == "JEqK") return cond("static_cast<int64_t>(" + a + ".bits) == static_cast<int64_t>(KCONST())");
        if (fam == "JNeK") return cond("static_cast<int64_t>(" + a + ".bits) != static_cast<int64_t>(KCONST())");
        if (fam == "JLtKS") return cond(a + ".I() < KCONST()");
        if (fam == "JLeKS") return cond(a + ".I() <= KCONST()");
        if (fam == "JGtKS") return cond(a + ".I() > KCONST()");
        if (fam == "JGeKS") return cond(a + ".I() >= KCONST()");
        if (fam == "JLtKU") return cond(a + ".U() < static_cast<uint64_t>(static_cast<uint32_t>(KCONST()))");
        if (fam == "JLeKU") return cond(a + ".U() <= static_cast<uint64_t>(static_cast<uint32_t>(KCONST()))");
        if (fam == "JGtKU") return cond(a + ".U() > static_cast<uint64_t>(static_cast<uint32_t>(KCONST()))");
        if (fam == "JGeKU") return cond(a + ".U() >= static_cast<uint64_t>(static_cast<uint32_t>(KCONST()))");
        if (fam == "FJLtK") return cond(a + ".F32() < KF32C()");
        if (fam == "FJLeK") return cond(a + ".F32() <= KF32C()");
        if (fam == "FJGtK") return cond(a + ".F32() > KF32C()");
        if (fam == "FJGeK") return cond(a + ".F32() >= KF32C()");
        if (fam == "FJNLtK") return cond("!(" + a + ".F32() < KF32C())");
        if (fam == "FJNLeK") return cond("!(" + a + ".F32() <= KF32C())");
        if (fam == "FJNGtK") return cond("!(" + a + ".F32() > KF32C())");
        if (fam == "FJNGeK") return cond("!(" + a + ".F32() >= KF32C())");
        if (fam == "BAndK") return wrap(a + ".bits = " + b + ".bits & static_cast<uint64_t>(static_cast<int64_t>(in.imm));");
        if (fam == "BOrK") return wrap(a + ".bits = " + b + ".bits | static_cast<uint64_t>(static_cast<int64_t>(in.imm));");
        if (fam == "BXorK") return wrap(a + ".bits = " + b + ".bits ^ static_cast<uint64_t>(static_cast<int64_t>(in.imm));");
        if (fam == "FAddK") return wrap(a + " = Slot::FromF32(" + b + ".F32() + KF32());");
        if (fam == "FSubK") return wrap(a + " = Slot::FromF32(" + b + ".F32() - KF32());");
        if (fam == "FMulK") return wrap(a + " = Slot::FromF32(" + b + ".F32() * KF32());");
        if (fam == "FDivK") return wrap(a + " = Slot::FromF32(" + b + ".F32() / KF32());");
        if (fam == "BAnd") return simple(a + ".bits = " + b + ".bits & " + c + ".bits;");
        if (fam == "BOr") return simple(a + ".bits = " + b + ".bits | " + c + ".bits;");
        if (fam == "BXor") return simple(a + ".bits = " + b + ".bits ^ " + c + ".bits;");
        if (fam == "Not") return simple(a + " = Slot::FromB(!" + b + ".B());");

        if (fam == "Call") {
            if (static_cast<size_t>(i.imm) >= M_.functions.size()) return false;
            const uint32_t callee = static_cast<uint32_t>(i.imm);
            const FunctionInfo& cf = M_.functions[callee];
            if (nativeFns_.count(callee))   // a native callee of this module: no lookup, the checks inlined
                out = "{ const RunStatus st_ = ::rscript::aot::CallDirect(e, &" + prefix_ + "_f" + N(callee) + ", " + N(callee) + ", " + N(i.a) + ", " + N(pc) + ", " + N(cf.numRegs) + ", " + N(cf.codeStart) +
                      "); if (st_ != RunStatus::Completed) return st_; R = ctx.stack.data() + rsa_base; }";
            else
                out = "{ const RunStatus st_ = ::rscript::aot::CallScript(e, " + N(callee) + ", " + N(i.a) + ", " + N(pc) +
                      "); if (st_ != RunStatus::Completed) return st_; R = ctx.stack.data() + rsa_base; }";
            return true;
        }
        if (fam == "Ret") return simple("const Slot v_ = " + a + "; R[0] = v_; ctx.frames.pop_back(); if (ctx.frames.empty()) ctx.ret = v_; return RunStatus::Completed;");
        if (fam == "RetN") return simple("for (uint32_t i_ = 0; i_ < " + N(i.b) + "u; ++i_) R[i_] = R[" + N(i.a) + " + i_]; ctx.frames.pop_back(); if (ctx.frames.empty()) ctx.ret = R[0]; return RunStatus::Completed;");
        if (fam == "RetV") return simple("ctx.frames.pop_back(); if (ctx.frames.empty()) ctx.ret = Slot(); return RunStatus::Completed;");
        return false;   // run it with the interpreter's own handler
    }

    const GenerateInput& gi_;
    const Module& M_;
    uint32_t fnIndex_;
    const FunctionInfo& fi_;
    const std::vector<std::string>& rootLines_;
    std::set<uint32_t>& labels_;
    const std::set<uint32_t>& nativeFns_;
    std::string prefix_;
};

}  // namespace

namespace detail {
// C++ for every function of the module that can run natively. `bodies` receives (function index, symbol) per generated function.
std::string EmitNativeFunctions(const GenerateInput& in, const std::string& symbolPrefix, std::vector<std::pair<uint32_t, std::string>>& bodies, GenerateStats& stats) {
    std::vector<std::string> lines;
    {
        std::string cur;
        for (const char ch : in.sourceText) {   // lines as the lexer counts them: split at '\n' (a CR before it is not part of the line)
            if (ch == '\n') { lines.push_back(cur); cur.clear(); }
            else if (ch != '\r') cur += ch;
        }
        lines.push_back(cur);
    }
    std::string out;
    const Module& m = *in.module;
    std::set<uint32_t> nativeFns;   // which functions get a body: direct calls between them need to know
    for (uint32_t f = 0; f < m.functions.size(); ++f) {
        std::set<uint32_t> labels;
        FunctionEmitter probe(in, f, lines, labels, nativeFns, symbolPrefix);
        if (probe.Eligible()) nativeFns.insert(f);
    }
    for (const uint32_t f : nativeFns) out += "RunStatus " + symbolPrefix + "_f" + std::to_string(f) + "(::rscript::aot::Env& e);\n";
    if (!nativeFns.empty()) out += "\n";
    for (uint32_t f = 0; f < m.functions.size(); ++f) {
        if (!nativeFns.count(f)) continue;
        std::set<uint32_t> labels;
        FunctionEmitter em(in, f, lines, labels, nativeFns, symbolPrefix);
        em.Eligible();   // collects the jump targets
        const std::string sym = symbolPrefix + "_f" + std::to_string(f);
        GenerateStats local;
        out += em.Emit(sym, local);
        stats.nativeInstructions += local.nativeInstructions;
        stats.steppedInstructions += local.steppedInstructions;
        ++stats.nativeFunctions;
        bodies.emplace_back(f, sym);
    }
    return out;
}
}  // namespace detail

}  // namespace rscript::aot
