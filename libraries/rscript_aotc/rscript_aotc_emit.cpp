// rscript_aotc_emit.cpp - Native AOT generator: one script function -> one C++ function.
//
// The generated function is what a programmer would write for the script function: typed parameters, typed local variables, C++ calls between
// functions, array elements read through a pointer and a length. What it keeps from the script language is every check (integer overflow, array
// bounds, division by zero, conversions), the execution budget, the call depth and the fault messages with file, line and script call stack.
//
//   f12_r f12(Env& e, int32_t d, int64_t fuel, int32_t r0, float r1)
//
// `fuel` is the budget left (a tick per backward jump and per call, like the interpreter) and travels in a CPU register: it goes in as a parameter
// and comes back with the result. A negative budget in the result means "left with a fault". `d` is how many calls may still be nested.
// Coroutines store what must survive in the frame the interpreter uses before every await, and load it back when they resume.
#include "rscript_aotc_flow.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>
#include <set>

namespace rscript::aot {
namespace gen {
namespace {

std::string N(uint64_t v) { return std::to_string(v); }

const char* Cpp(Ty t) {
    switch (t) {
        case Ty::Bool: return "bool";
        case Ty::I8: return "int8_t"; case Ty::I16: return "int16_t"; case Ty::I32: return "int32_t"; case Ty::I64: return "int64_t";
        case Ty::U8: return "uint8_t"; case Ty::U16: return "uint16_t"; case Ty::U32: return "uint32_t"; case Ty::U64: return "uint64_t";
        case Ty::F32: return "float"; case Ty::F64: return "double";
        default: return "uint64_t";
    }
}
bool Is64(Ty t) { return t == Ty::U64 || t == Ty::Raw || t == Ty::Ref || t == Ty::None; }   // uint64_t in C++
bool SameCpp(Ty a, Ty b) { return a == b || (Is64(a) && Is64(b)); }

// `expr` of type `have` as a `want`: the value the same 64 bits stand for.
std::string Conv(const std::string& expr, Ty have, Ty want) {
    if (SameCpp(have, want)) return expr;
    if (want == Ty::Bool && !IsFloat(have)) return "(" + expr + " != 0)";
    if (!IsFloat(have) && !IsFloat(want)) return std::string(Cpp(want)) + "(" + expr + ")";
    const std::string bits = IsFloat(have) ? "Bits(" + expr + ")" : Is64(have) ? expr : "uint64_t(" + expr + ")";
    return Is64(want) ? bits : "From<" + std::string(Cpp(want)) + ">(" + bits + ")";
}

template <class T> std::string Decimal(T v, const char* suffix) {
    char buf[64];
    const auto r = std::to_chars(buf, buf + sizeof buf, v);
    std::string s(buf, r.ptr);
    if (s.find_first_of(".e") == std::string::npos) s += ".0";
    return s + suffix;
}
// The constant with these slot bits as a C++ literal.
std::string Lit(uint64_t bits, Ty t) {
    const int64_t i = static_cast<int64_t>(bits);
    char hex[40];
    std::snprintf(hex, sizeof hex, "0x%llxull", static_cast<unsigned long long>(bits));
    switch (t) {
        case Ty::Bool: return bits ? "true" : "false";
        case Ty::I8: case Ty::I16: return std::string(Cpp(t)) + "(" + std::to_string(i) + ")";
        case Ty::U8: case Ty::U16: return std::string(Cpp(t)) + "(" + std::to_string(bits & 0xFFFFu) + ")";
        case Ty::I32: { const int32_t v = static_cast<int32_t>(bits); return v == std::numeric_limits<int32_t>::min() ? "(-2147483647 - 1)" : std::to_string(v); }
        case Ty::U32: return std::to_string(static_cast<uint32_t>(bits)) + "u";
        case Ty::I64: return i == std::numeric_limits<int64_t>::min() ? "(-9223372036854775807ll - 1)" : "int64_t(" + std::to_string(i) + ")";
        case Ty::F32: { float f; const uint32_t u = static_cast<uint32_t>(bits); std::memcpy(&f, &u, 4); return std::isfinite(f) ? Decimal(f, "f") : "From<float>(" + std::string(hex) + ")"; }
        case Ty::F64: { double d; std::memcpy(&d, &bits, 8); return std::isfinite(d) ? Decimal(d, "") : "From<double>(" + std::string(hex) + ")"; }
        default: return bits < 1000000 ? "uint64_t(" + N(bits) + ")" : std::string(hex);
    }
}

std::string LineComment(std::string s) {
    for (char& c : s) if (c == '\r' || c == '\n' || c == '\0' || c == '\t') c = ' ';
    while (!s.empty() && (s.back() == '\\' || s.back() == ' ')) s.pop_back();   // a trailing backslash would splice the next line into the comment
    return s;
}

class FunctionEmitter {
public:
    FunctionEmitter(const GenerateInput& gi, const ModuleInfo& mi, uint32_t index, const std::vector<std::string>& lines)
        : gi_(gi), mi_(mi), m_(mi.m), index_(index), fi_(mi.m.functions[index]), sig_(mi.funcs[index]), framed_(!sig_.direct), lines_(lines), f_(mi, index) {}

    Flow& TheFlow() { return f_; }
    const std::set<uint32_t>& Outlined() const { return outlined_; }   // callees this function reaches through fN_out

    std::string Emit(GenerateStats& st) {
        o_.clear();
        o_ += "// ---- " + LineComment(fi_.stableId) + "\n";
        std::string names;
        for (size_t i = 0; i < fi_.paramNames.size() && i < 24; ++i) names += (i ? ", r" : "r") + N(i) + " = " + fi_.paramNames[i];
        if (!names.empty()) o_ += "//   " + LineComment(names) + (fi_.paramNames.size() > 24 ? ", ..." : "") + "\n";
        o_ += (framed_ ? FramedSignature(index_) : Signature(mi_, index_, true, &f_)) + " {\n";
        if (f_.needsFrame || framed_) {
            Line("const uint32_t base = e.sp;");
            Line("if (!EnterFrame(e, base, " + N(fi_.numRegs) + ")) " + Fail("FaultAt(e, " + N(fi_.codeStart) + ", fuel, Why::StackLimit)"));
        }
        Declarations();
        if (!fi_.resumes.empty()) {   // a coroutine that was suspended: load what is alive there and continue
            Line("switch (pc) {");
            for (size_t b = 0; b < f_.blocks.size(); ++b) {
                if (f_.blocks[b].resume < 0) continue;
                const ResumePoint& r = fi_.resumes[static_cast<size_t>(f_.blocks[b].resume)];
                std::string load;
                std::vector<int32_t> set = f_.blocks[b].liveIn;
                for (const int32_t w : set) load += Var(w).name + " = " + FromSlot(Home(Var(w).reg), Var(w).ty) + "; ";
                for (const int32_t w : f_.blocks[b].liveIn) {   // views are loaded through the root of a copied array handle (Flow::rootOf)
                    const int32_t root = f_.rootOf[static_cast<size_t>(w)];
                    if (std::find(set.begin(), set.end(), root) != set.end()) continue;
                    if (std::none_of(f_.views.begin(), f_.views.end(), [&](const ViewKey& k) { return !k.global && k.id == static_cast<uint32_t>(root); })) continue;
                    set.push_back(root);
                    load += Var(root).name + " = " + Var(w).name + "; ";
                }
                Line("    case " + N(r.pc) + ": " + load + "goto " + EntryLabel(b, -1) + ";   // '" + LineComment(r.id) + "'");
            }
            Line("    default: break;");
            Line("}");
        }
        for (size_t r = 0; r < sig_.params.size(); ++r) {   // parameters that arrive in the frame, live in memory, or the garbage collectors have to see
            const int32_t w = f_.paramWeb[r];
            const uint32_t reg = static_cast<uint32_t>(r);
            if (w >= 0) {
                if (framed_) Line(Var(w).name + " = " + FromSlot(Home(reg), Var(w).ty) + ";");
                else if (Var(w).home) Line(Home(reg) + ".bits = " + Var(w).name + ";");
            } else if (f_.regionOf[r] >= 0) {
                if (!framed_) Line(MemStore(reg, "r" + N(r), sig_.params[r].ty));
                else if (!f_.regions[static_cast<size_t>(f_.regionOf[r])].onStack) Line(MemStore(reg, FromSlot(Home(reg), sig_.params[r].ty), sig_.params[r].ty));
            }
        }
        uint32_t lastPc = 0xFFFFFFFFu;
        for (size_t b = 0; b < f_.blocks.size(); ++b) {
            Labels(b);
            for (uint32_t i = f_.blocks[b].first; i < f_.blocks[b].last; ++i) {
                const Node& n = f_.nodes[i];
                block_ = b;
                at_ = i;
                pc_ = n.pc;
                if (n.pc != lastPc) { SourceLine(n.pc); lastPc = n.pc; ++st.nativeInstructions; }
                stepped_ = false;
                Operation(n);
                if (stepped_) { ++st.steppedInstructions; --st.nativeInstructions; }
            }
        }
        const Node& last = f_.nodes.back();
        const Op lastOp = static_cast<Op>(last.in.op);
        if (!IsTerminator(lastOp)) Line(Fail("FaultAt(e, " + N(last.pc) + ", fuel, Why::RanOff)"));
        o_ += "}\n\n";
        return o_;
    }

    // "static f3_r f3(Env& e, int32_t d, int64_t fuel, int32_t r0)"
    static std::string Signature(const ModuleInfo& mi, uint32_t f, bool names, const Flow* flow) {
        const FuncSig& s = mi.funcs[f];
        std::string r = "f" + N(f) + "_r f" + N(f) + "(Env& e, int32_t d, int64_t fuel";
        for (size_t i = 0; i < s.params.size(); ++i) {
            r += std::string(", ") + Cpp(s.params[i].ty);
            if (!names) continue;
            if (flow->paramWeb[i] >= 0) r += " " + flow->webs[static_cast<size_t>(flow->paramWeb[i])].name;
            else if (flow->regionOf[i] >= 0) r += " r" + N(i);
        }
        return r + ")";
    }

    // Coroutines, and functions with very many parameters: arguments and results stay in the frame, the result is the budget.
    static std::string FramedSignature(uint32_t f) { return "int64_t f" + N(f) + "(Env& e, int32_t d, int64_t fuel, uint32_t pc)"; }

private:
    // ---- text ----------------------------------------------------------------------------------------------------------------------------
    void Line(const std::string& s) { o_ += "    " + s + "\n"; }
    const Web& Var(int32_t w) const { return f_.webs[static_cast<size_t>(w)]; }
    std::string Fail(const std::string& fault) const { return framed_ ? "return " + fault + ";" : "return {" + fault + "};"; }
    std::string FailWhy(const char* why) const { return Fail("FaultAt(e, " + N(pc_) + ", fuel, Why::" + why + ")"); }
    std::string FailPending() const { return Fail("FaultPending(e, " + N(pc_) + ", fuel)"); }

    void SourceLine(uint32_t pc) {
        if (pc >= m_.dbgLine.size()) return;
        const uint32_t line = m_.dbgLine[pc];
        const uint16_t file = pc < m_.dbgFile.size() ? m_.dbgFile[pc] : static_cast<uint16_t>(0);
        if (!line || (line == lastLine_ && file == lastFile_)) return;
        lastLine_ = line;
        lastFile_ = file;
        const std::string path = file < m_.files.size() ? m_.files[file] : std::string();
        if (path == gi_.rootPath && line <= lines_.size()) Line("// " + N(line) + " | " + LineComment(lines_[line - 1]));
        else Line("// " + LineComment(path) + ":" + N(line));
    }

    void Declarations() {
        bool usesG = false;
        std::set<uint32_t> natives;
        for (const Node& n : f_.nodes) {
            switch (static_cast<Op>(n.in.op)) {
                case Op::LoadG: case Op::StoreG: case Op::LdGA: case Op::StGA: case Op::LdGIdx: case Op::StGIdx: usesG = true; break;
                case Op::CallN: if (mi_.natives[static_cast<size_t>(n.in.imm)].lib.empty() && !mi_.natives[static_cast<size_t>(n.in.imm)].toString && InLoop(n.pc)) natives.insert(static_cast<uint32_t>(n.in.imm)); break;
                default: break;
            }
        }
        for (const ViewKey& v : f_.views) if (v.global) usesG = true;
        if (usesG) Line("Slot* const G = e.G;");
        bound_ = natives;
        for (const uint32_t n : natives) {   // host functions called in a loop are looked up once
            if (mi_.natives[n].rets.size() > 1) Line("const NativeFunction* const n" + N(n) + " = e.nat[" + N(n) + "];   // " + LineComment(m_.natives[n].signature));
            else Line("const " + NativeType(n) + " n" + N(n) + "(e.nat[" + N(n) + "]);   // " + LineComment(m_.natives[n].signature));
        }
        std::map<std::string, std::vector<std::string>> vars;
        for (const Web& w : f_.webs) if (!w.param || framed_) vars[Cpp(w.ty)].push_back(w.name + (w.init ? " = 0" : ""));
        for (const auto& kv : vars) {
            std::string s = kv.first + " ";
            size_t len = 0;
            for (size_t i = 0; i < kv.second.size(); ++i) {
                s += (i ? ", " : "") + kv.second[i];
                if (s.size() - len > 140 && i + 1 < kv.second.size()) { s += ";"; Line(s); s = kv.first + " "; len = 0; ++i; s += kv.second[i]; }
            }
            Line(s + ";");
        }
        for (const Region& g : f_.regions) if (!g.onStack) Line(std::string(g.ty == Ty::None ? "Slot" : Cpp(g.ty)) + " m" + N(g.first) + "[" + N(g.count) + "];");
        if (!f_.views.empty()) {
            std::string s = "View ";
            for (size_t i = 0; i < f_.views.size(); ++i) s += (i ? ", v" : "v") + N(i);
            Line(s + ";");
        }
    }

    std::string NativeType(uint32_t n) const {
        const NativeSig& s = mi_.natives[n];
        std::string t = std::string("Native<") + (s.rets.empty() ? "void" : Cpp(s.rets[0].ty)) + "(";
        for (size_t i = 0; i < s.args.size(); ++i) t += (i ? ", " : "") + std::string(Cpp(s.args[i].ty));
        return t + ")>";
    }
    bool InLoop(uint32_t pc) const {
        for (const Node& n : f_.nodes) if (n.pc >= pc && IsJump(n.in.op) && static_cast<uint32_t>(n.in.imm) <= pc) return true;
        return false;
    }

    // ---- values ----------------------------------------------------------------------------------------------------------------------------
    std::string FromSlot(const std::string& slot, Ty t) const { return Is64(t) ? slot + ".bits" : "Ld<" + std::string(Cpp(t)) + ">(" + slot + ")"; }
    std::string ToSlotStore(const std::string& slot, const std::string& expr, Ty t) const { return Is64(t) ? slot + ".bits = " + expr + ";" : "St(" + slot + ", " + expr + ");"; }
    // A register of a memory region. `index`: run-time index relative to the region (empty: the register itself).
    std::string MemCell(uint32_t reg, const std::string& index = std::string()) const {
        const Region& g = f_.regions[static_cast<size_t>(f_.regionOf[reg])];
        if (g.onStack) return "e.S[base + " + N(reg) + (index.empty() ? "" : " + " + index) + "]";
        return "m" + N(g.first) + "[" + (index.empty() ? N(reg - g.first) : reg == g.first ? index : N(reg - g.first) + " + " + index) + "]";
    }
    std::string MemLoad(uint32_t reg, Ty want, const std::string& index = std::string()) const {
        const Region& g = f_.regions[static_cast<size_t>(f_.regionOf[reg])];
        return g.ty != Ty::None ? Conv(MemCell(reg, index), g.ty, want) : FromSlot(MemCell(reg, index), want);
    }
    std::string MemStore(uint32_t reg, const std::string& expr, Ty have, const std::string& index = std::string()) const {
        const Region& g = f_.regions[static_cast<size_t>(f_.regionOf[reg])];
        return g.ty != Ty::None ? MemCell(reg, index) + " = " + Conv(expr, have, g.ty) + ";" : ToSlotStore(MemCell(reg, index), expr, have);
    }
    std::string Get(const Opnd& o, Ty want) const {
        if (o.web >= 0) return Conv(Var(o.web).name, Var(o.web).ty, want);
        return MemLoad(o.reg, want);
    }
    // `reg = expr` where expr has type `have`.
    std::string Put(const Opnd& o, const std::string& expr, Ty have) const {
        if (o.web < 0) return MemStore(o.reg, expr, have);
        const Web& w = Var(o.web);
        std::string s = w.name + " = " + Conv(expr, have, w.ty) + ";";
        if (w.home) s += " e.S[base + " + N(w.reg) + "].bits = " + w.name + ";";
        return s;
    }
    bool IsVar(const Opnd& o, Ty t) const { return o.web >= 0 && SameCpp(Var(o.web).ty, t) && !Var(o.web).home; }
    Ty TyOfOpnd(const Opnd& o) const { const Ty t = f_.OpndTy(o); return t == Ty::None ? Ty::Raw : t; }
    std::string Home(uint32_t reg) const { return "e.S[base + " + N(reg) + "]"; }
    std::string StoreHome(const Opnd& o) const {   // the operand as a slot of the frame
        if (o.web < 0 && f_.regions[static_cast<size_t>(f_.regionOf[o.reg])].onStack) return std::string();
        if (o.web >= 0 && Var(o.web).home) return std::string();
        const Ty t = TyOfOpnd(o);
        return ToSlotStore(Home(o.reg), Get(o, t), t) + " ";
    }
    std::string LoadHome(const Opnd& o) const {
        if (o.web < 0 && f_.regions[static_cast<size_t>(f_.regionOf[o.reg])].onStack) return std::string();
        const Ty t = TyOfOpnd(o);
        return Put(o, FromSlot(Home(o.reg), t), t) + " ";
    }
    // A statement that fills a `t` variable, then the assignment to the operand: `make(name)` is the statement.
    template <class F> std::string Into(const Opnd& o, Ty t, F make) const {
        if (IsVar(o, t)) return make(Var(o.web).name);
        return std::string(Cpp(t)) + " t_; " + make(std::string("t_")) + " " + Put(o, "t_", t);
    }

    // ---- control flow ------------------------------------------------------------------------------------------------------------------------
    bool LoadsOnEntry(size_t b, int64_t from) const { return !f_.blocks[b].hoist.empty() && (from < 0 || !f_.blocks[b].loop[static_cast<size_t>(from)]); }
    std::string EntryLabel(size_t b, int64_t from) const { return (LoadsOnEntry(b, from) ? "P" : "L") + N(b); }
    void Labels(size_t b) {
        const Block& bl = f_.blocks[b];
        const bool falls = b > 0 && f_.blocks[b - 1].falls;
        bool outside = bl.resume >= 0, inside = false;   // explicit jumps to the two labels
        for (const uint32_t p : bl.pred) {
            const bool byJump = !(p + 1 == b && f_.blocks[p].falls) || IsJump(f_.nodes[f_.blocks[p].last - 1].in.op);
            if (!byJump) continue;
            if (IsAwait(static_cast<Op>(f_.nodes[f_.blocks[p].last - 1].in.op))) continue;
            (LoadsOnEntry(b, p) ? outside : inside) = true;
        }
        if (bl.hoist.empty()) {
            if (outside || inside) o_ += "L" + N(b) + ":;\n";
            return;
        }
        if (falls && !LoadsOnEntry(b, static_cast<int64_t>(b) - 1)) { Line("goto L" + N(b) + ";"); inside = true; }
        if (outside) o_ += "P" + N(b) + ":;\n";
        for (const int32_t v : bl.hoist) Line(LoadViewText(v));
        o_ += "L" + N(b) + ":;\n";
    }
    std::string LoadViewText(int32_t v) const {
        const ViewKey& k = f_.views[static_cast<size_t>(v)];
        const std::string h = k.global ? "G[" + N(k.id) + "].bits" : Conv(Var(static_cast<int32_t>(k.id)).name, Var(static_cast<int32_t>(k.id)).ty, Ty::Raw);
        const std::string w = "<" + N(Width(k.elem)) + ">(e, ";
        return k.stride ? "LoadView" + w + h + ", " + N(k.stride) + ", " + N(k.elem) + ", v" + N(static_cast<uint64_t>(v)) + ");" : "LoadRawView" + w + h + ", " + N(k.elem) + ", v" + N(static_cast<uint64_t>(v)) + ");";
    }
    // Jump to the target of the current instruction; a backward jump costs a tick.
    std::string Jump(const Instr& in) const {
        const uint32_t target = static_cast<uint32_t>(in.imm);
        const size_t b = static_cast<size_t>(f_.blockAt[target - fi_.codeStart]);
        std::string s;
        if (target <= pc_) s = "if (--fuel < 0) " + Fail("FaultBudget(e, " + N(pc_) + ", false)") + " ";
        return s + "goto " + EntryLabel(b, static_cast<int64_t>(block_)) + ";";
    }
    void Branch(const Instr& in, const std::string& cond) { Line("if (" + cond + ") { " + Jump(in) + " }"); }

    // ---- arrays ------------------------------------------------------------------------------------------------------------------------------
    uint32_t Width(TypeId elem) const { const auto* l = ::rscript::detail::ArrLayoutOf(m_, elem); return l ? l->width : 8; }
    // Makes the view of an element access current; returns its name.
    std::string ViewOf(const Node& n, TypeId elem, const Opnd& array, uint32_t stride, std::string& pre) const {
        if (n.view >= 0) {
            if (n.loadView) pre += LoadViewText(n.view) + " ";
            return "v" + N(static_cast<uint64_t>(n.view));
        }
        pre += "View t_v; " + std::string(stride ? "LoadView<" : "LoadRawView<") + N(Width(elem)) + ">(e, " + Get(array, Ty::Raw) + ", " + (stride ? N(stride) + ", " : "") + N(elem) + ", t_v); ";
        return "t_v";
    }
    static std::string Pos(const std::string& index, uint32_t stride, uint32_t field) {
        std::string at = stride > 1 ? index + " * " + N(stride) : index;
        return field ? at + " + " + N(field) : at;
    }
    // Field `l` of an element <-> a register.
    std::string ElemLoad(const std::string& view, const std::string& pos, TypeId elem, const Leaf& l, const Opnd& dst) const {
        return Put(dst, "Elem<" + N(Width(elem)) + ", " + Cpp(l.ty) + ">(" + view + ", " + pos + ")", l.ty == Ty::None ? Ty::Ref : l.ty);
    }
    std::string ElemStore(const std::string& view, const std::string& pos, TypeId elem, const Leaf& l, const Opnd& src) const {
        return "SetElem<" + N(Width(elem)) + ", " + Cpp(l.ty) + ">(" + view + ", " + pos + ", " + Get(src, l.ty == Ty::None ? Ty::Raw : l.ty) + ");";
    }

    // ---- frame operations ----------------------------------------------------------------------------------------------------------------------
    std::string StoreUses(const Node& n) const {
        std::string s;
        std::set<uint32_t> done;
        for (const Opnd& o : n.use) if (done.insert(o.reg).second) s += StoreHome(o);
        for (const int32_t w : n.save) if (done.insert(Var(w).reg).second) { Opnd o; o.reg = Var(w).reg; o.web = w; s += StoreHome(o); }
        return s;
    }
    std::string LoadDefs(const Node& n) const { std::string s; for (const Opnd& o : n.def) s += LoadHome(o); return s; }
    // Runs the instruction with the interpreter's own handler: for what is neither hot nor simple (spawn, await, span copies).
    void Step(const Node& n) {
        stepped_ = true;
        const bool await = IsAwait(static_cast<Op>(n.in.op));
        const std::string call = "StepAt(e, " + N(n.pc) + ", base, fuel, " + (framed_ ? "true" : "false") + ")";
        if (await) { Line(StoreUses(n)); Line("return " + call + ";"); return; }   // suspended (or a fault): execution continues at the resume point
        Line("{ " + StoreUses(n) + "fuel = " + call + "; if (fuel < 0) " + Fail("kLeft") + " " + LoadDefs(n) + "}");
    }

    void Return(const Node& n) {
        if (framed_) {
            std::string s;
            for (size_t i = 0; i < n.use.size(); ++i) { const Ty t = TyOfOpnd(n.use[i]); s += std::string("const ") + Cpp(t) + " t" + N(i) + " = " + Get(n.use[i], t) + "; "; }
            for (size_t i = 0; i < n.use.size(); ++i) s += ToSlotStore(Home(static_cast<uint32_t>(i)), "t" + N(i), TyOfOpnd(n.use[i])) + " ";
            Line("{ " + s + "return fuel; }");
            return;
        }
        std::string s = "fuel";
        for (size_t i = 0; i < n.use.size() && i < sig_.rets.size(); ++i) s += ", " + Get(n.use[i], sig_.rets[i].ty);
        Line(f_.needsFrame ? "{ const f" + N(index_) + "_r t_{" + s + "}; e.sp = base; return t_; }" : "return {" + s + "};");
    }

    void Call(const Node& n) {
        const uint32_t callee = static_cast<uint32_t>(n.in.imm);
        const FuncSig& s = mi_.funcs[callee];
        std::string args;
        for (size_t i = 0; i < n.use.size(); ++i) args += ", " + Get(n.use[i], s.params[i].ty);
        const std::string f = "f" + N(callee);
        outlined_.insert(callee);
        const std::string out = f + "_out(e, d, fuel, " + N(pc_) + args + ")";
        std::string r = "{ ";
        if (s.direct) r += "const " + f + "_r c_ = ((--fuel | (d - 1)) >= 0) ? " + f + "(e, d - 1, fuel" + args + ") : " + out + "; ";
        else r += "--fuel; const " + f + "_r c_ = " + out + "; ";
        r += "fuel = c_.fuel; if (fuel < 0) " + Fail("Unwind(e, " + N(pc_) + ")");
        for (size_t i = 0; i < n.def.size(); ++i) r += " " + Put(n.def[i], "c_.r" + N(i), s.rets[i].ty);
        Line(r + " }");
    }

    void CallNative(const Node& n) {
        const uint32_t index = static_cast<uint32_t>(n.in.imm);
        const NativeSig& s = mi_.natives[index];
        std::string args;
        for (size_t i = 0; i < n.use.size(); ++i) args += (i ? ", " : "") + Get(n.use[i], s.args[i].ty);
        if (!s.lib.empty()) { Line(Put(n.def[0], "lib::" + s.lib + "(" + args + ")", s.rets[0].ty)); return; }
        if (s.toString) {
            const Ty t = IsSigned(s.args[0].ty) ? Ty::I64 : IsInt(s.args[0].ty) ? Ty::U64 : IsFloat(s.args[0].ty) ? Ty::F64 : Ty::Bool;
            const std::string x = s.args[0].ty == Ty::F32 ? "double(" + args + ")" : Get(n.use[0], t);
            if (n.def[0].web >= 0 && Var(n.def[0].web).text) { Line(Put(n.def[0], s.args[0].ty == Ty::F32 ? x : Get(n.use[0], t), t) + "   // ToString"); return; }
            Line("{ uint64_t t_; if (!ToString(e, t_, " + x + ")) " + FailPending() + " " + Put(n.def[0], "t_", Ty::Ref) + " NativeSafePoint(e); }");
            return;
        }
        const std::string fail = Fail("FaultNative(e, " + N(pc_) + ", fuel, " + N(index) + ")");
        const std::string after = s.newRefs ? " NativeSafePoint(e);" : "";
        if (!args.empty()) args = ", " + args;
        const bool isBound = bound_.count(index) != 0;
        const std::string target = isBound ? "n" + N(index) : s.rets.size() > 1 ? "e.nat[" + N(index) + "]" : NativeType(index) + "(e.nat[" + N(index) + "])";
        if (!isBound) Line("// " + LineComment(m_.natives[index].signature));
        if (s.rets.empty()) { Line("if (!InvokeVoid(e, " + target + args + ")) " + fail); return; }
        if (s.rets.size() == 1) {
            if (n.def[0].web >= 0 && SameCpp(Var(n.def[0].web).ty, s.rets[0].ty) && !Var(n.def[0].web).home) {
                Line("if (!Invoke(e, " + target + ", " + Var(n.def[0].web).name + args + ")) " + fail + after);
            } else {
                Line("{ " + std::string(Cpp(s.rets[0].ty)) + " t_; if (!Invoke(e, " + target + ", t_" + args + ")) " + fail + " " + Put(n.def[0], "t_", s.rets[0].ty) + after + " }");
            }
            return;
        }
        std::string r = "{ Slot t_[" + N(std::max(s.rets.size(), s.args.size())) + "]; if (!InvokeMulti(e, " + target + ", t_" + args + ")) " + fail;
        for (size_t i = 0; i < n.def.size(); ++i) r += " " + Put(n.def[i], FromSlot("t_[" + N(i) + "]", s.rets[i].ty), s.rets[i].ty);
        Line(r + after + " }");
    }

    // ---- one operation -------------------------------------------------------------------------------------------------------------------------
    void Operation(const Node& n) {
        const Instr& in = n.in;
        const Op op = static_cast<Op>(in.op);
        const std::string at = N(pc_);
        auto k32 = [&] { return Lit(static_cast<uint32_t>(in.imm), Ty::F32); };
        auto cond = [&](const std::string& c) { Branch(in, c); };
        auto floatK = [&](const char* o) { Line(Put(n.def[0], Get(n.use[0], Ty::F32) + " " + o + " " + k32(), Ty::F32)); };
        auto fcmp = [&](const char* o, bool negate) {
            const std::string c = Get(n.use[0], Ty::F32) + " " + o + " " + Lit(static_cast<uint32_t>(CompareConst(in)), Ty::F32);
            cond(negate ? "!(" + c + ")" : c);
        };
        auto icmp = [&](const char* o, bool isSigned) {   // a register against a 32-bit constant
            const Ty t = f_.OpndTy(n.use[0]);
            const int32_t k = CompareConst(in);
            if (isSigned && t == Ty::I32) cond(Get(n.use[0], t) + " " + o + " " + Lit(static_cast<uint64_t>(static_cast<int64_t>(k)), t));
            else if (!isSigned && t == Ty::U32) cond(Get(n.use[0], t) + " " + o + " " + Lit(static_cast<uint32_t>(k), t));
            else if (isSigned) cond(Get(n.use[0], Ty::I64) + " " + o + " " + Lit(static_cast<uint64_t>(static_cast<int64_t>(k)), Ty::I64));
            else cond(Get(n.use[0], Ty::U64) + " " + o + " " + Lit(static_cast<uint32_t>(k), Ty::U64));
        };
        auto bitEq = [&](bool equal) {
            const Ty t = TyOfOpnd(n.use[0]);
            const uint64_t k = static_cast<uint64_t>(static_cast<int64_t>(CompareConst(in)));
            if (t == Ty::Bool && k <= 1) cond(((k == 1) == equal ? "" : "!") + Get(n.use[0], t));
            else if (t == Ty::I32) cond(Get(n.use[0], t) + (equal ? " == " : " != ") + Lit(k, t));
            else cond(Get(n.use[0], Ty::U64) + (equal ? " == " : " != ") + Lit(k, Ty::U64));
        };
        auto bitwise = [&](const char* o, const std::string& rhs, Ty t) {   // in the operands' own type: the result stays a normal value of it
            Line(Put(n.def[0], std::string(Cpp(t)) + "(" + Get(n.use[0], t) + " " + o + " " + rhs + ")", t));
        };
        switch (op) {
            case Op::Nop: return;
            case Op::Mov: { const Ty t = n.use[0].web < 0 && n.def[0].web >= 0 ? Var(n.def[0].web).ty : TyOfOpnd(n.use[0]); Line(Put(n.def[0], Get(n.use[0], t), t)); return; }
            case Op::LoadK: Constant(n, m_.constants[static_cast<size_t>(in.imm)]); return;
            case Op::LoadI: Constant(n, static_cast<uint64_t>(static_cast<int64_t>(in.imm))); return;
            case Op::LoadStr: Line(Put(n.def[0], Lit(static_cast<uint64_t>(in.imm), Ty::Raw), Ty::Raw) + "   // \"" + LineComment(m_.strings[static_cast<size_t>(in.imm)].substr(0, 60)) + "\""); return;
            case Op::LoadG: { const Ty t = TyOfOpnd(n.def[0]); Line(Put(n.def[0], FromSlot("G[" + N(static_cast<uint64_t>(in.imm)) + "]", t), t)); return; }
            case Op::StoreG: Line(GlobalStore("G[" + N(static_cast<uint64_t>(in.imm)) + "]", static_cast<uint32_t>(in.imm), n.use[0])); return;
            case Op::LoadX: Line("{ uint64_t t_; if (!ReadExtern(e, " + N(static_cast<uint64_t>(in.imm)) + ", t_)) " + FailPending() + " " + Put(n.def[0], "t_", Ty::Raw) + " }"); return;
            case Op::StoreX: Line("if (!WriteExtern(e, " + N(static_cast<uint64_t>(in.imm)) + ", " + Get(n.use[0], Ty::Raw) + ")) " + FailPending()); return;
            case Op::Jmp: Line(Jump(in)); return;
            case Op::JmpF: cond("!" + Get(n.use[0], Ty::Bool)); return;
            case Op::JmpT: cond(Get(n.use[0], Ty::Bool)); return;
            case Op::JEqK: bitEq(true); return;
            case Op::JNeK: bitEq(false); return;
            case Op::JLtKS: icmp("<", true); return;
            case Op::JLeKS: icmp("<=", true); return;
            case Op::JGtKS: icmp(">", true); return;
            case Op::JGeKS: icmp(">=", true); return;
            case Op::JLtKU: icmp("<", false); return;
            case Op::JLeKU: icmp("<=", false); return;
            case Op::JGtKU: icmp(">", false); return;
            case Op::JGeKU: icmp(">=", false); return;
            case Op::FJLtK: fcmp("<", false); return;
            case Op::FJLeK: fcmp("<=", false); return;
            case Op::FJGtK: fcmp(">", false); return;
            case Op::FJGeK: fcmp(">=", false); return;
            case Op::FJNLtK: fcmp("<", true); return;
            case Op::FJNLeK: fcmp("<=", true); return;
            case Op::FJNGtK: fcmp(">", true); return;
            case Op::FJNGeK: fcmp(">=", true); return;
            case Op::FAddK: floatK("+"); return;
            case Op::FSubK: floatK("-"); return;
            case Op::FMulK: floatK("*"); return;
            case Op::FDivK: floatK("/"); return;
            case Op::BAnd: case Op::BOr: case Op::BXor: {
                const Ty x = f_.OpndTy(n.use[0]), y = f_.OpndTy(n.use[1]);
                const Ty t = x == y && (IsInt(x) || x == Ty::Bool) ? x : Ty::U64;
                bitwise(op == Op::BAnd ? "&" : op == Op::BOr ? "|" : "^", Get(n.use[1], t), t);
                return;
            }
            case Op::BAndK: case Op::BOrK: case Op::BXorK: {
                const Ty x = f_.OpndTy(n.use[0]);
                const Ty t = x == Ty::I32 || x == Ty::I64 ? x : Ty::U64;
                bitwise(op == Op::BAndK ? "&" : op == Op::BOrK ? "|" : "^", Lit(static_cast<uint64_t>(static_cast<int64_t>(in.imm)), t), t);
                return;
            }
            case Op::Not: Line(Put(n.def[0], "!" + Get(n.use[0], Ty::Bool), Ty::Bool)); return;
            case Op::EqStr: Line(Put(n.def[0], "StringEqual(e, " + Get(n.use[0], Ty::Raw) + ", " + Get(n.use[1], Ty::Raw) + ")", Ty::Bool)); return;
            case Op::NeStr: Line(Put(n.def[0], "!StringEqual(e, " + Get(n.use[0], Ty::Raw) + ", " + Get(n.use[1], Ty::Raw) + ")", Ty::Bool)); return;
            case Op::Concat: case Op::ConcatN: {
                std::string parts;
                bool numbers = false;
                for (const Opnd& o : n.use) if (o.web >= 0 && Var(o.web).text) numbers = true;
                if (numbers) {
                    for (size_t i = 0; i < n.use.size(); ++i) {
                        const bool number = n.use[i].web >= 0 && Var(n.use[i].web).text;
                        parts += (i ? ", " : "") + std::string(number ? "Text(" : "Text::Of(") + Get(n.use[i], number ? Var(n.use[i].web).ty : Ty::Raw) + ")";
                    }
                    Line("{ const Text p_[] = {" + parts + "}; uint64_t t_; if (!Concat(e, t_, p_, " + N(n.use.size()) + ")) " + FailPending() + " " + Put(n.def[0], "t_", Ty::Ref) + " }");
                    return;
                }
                for (size_t i = 0; i < n.use.size(); ++i) parts += (i ? ", " : "") + std::string("Slot::FromU(") + Get(n.use[i], Ty::Raw) + ")";
                Line("{ const Slot p_[] = {" + parts + "}; uint64_t t_; if (!Concat(e, t_, p_, " + N(n.use.size()) + ")) " + FailPending() + " " + Put(n.def[0], "t_", Ty::Ref) + " }");
                return;
            }
            case Op::Cvt: Convert(n, static_cast<Ty>(static_cast<uint32_t>(in.imm) >> 8), static_cast<Ty>(static_cast<uint32_t>(in.imm) & 0xFFu)); return;
            case Op::Call: Call(n); return;
            case Op::CallN: CallNative(n); return;
            case Op::Ret: case Op::RetN: case Op::RetV: Return(n); return;
            case Op::Trap: Line(Fail("FaultTrap(e, " + at + ", fuel, " + N(static_cast<uint64_t>(in.imm)) + ")")); return;

            // ---- fixed-size arrays
            case Op::IdxMul: {
                const std::string ix = Get(n.use[0], Ty::U64);
                Line("if (" + ix + " >= " + N(static_cast<uint32_t>(in.imm)) + "u) " + Fail("FaultIndex(e, " + at + ", fuel, " + ix + ", " + N(static_cast<uint32_t>(in.imm)) + ", \"array\")") + " " +
                     Put(n.def[0], in.c == 1 ? ix : ix + " * " + N(in.c), Ty::U64));
                return;
            }
            case Op::LdRA: case Op::StRA: case Op::LdGA: case Op::StGA: {
                const bool load = op == Op::LdRA || op == Op::LdGA, global = op == Op::LdGA || op == Op::StGA;
                const Opnd& v = load ? n.def[0] : n.use[0];
                const std::string ix = Get(load ? n.use[0] : n.use[1], Ty::U64);
                const uint32_t count = global ? in.b : static_cast<uint32_t>(in.imm) & 0xFFFFu;
                const std::string check = "if (" + ix + " >= " + N(count) + "u) " + Fail("FaultIndex(e, " + at + ", fuel, " + ix + ", " + N(count) + ", \"array\")") + " ";
                if (global) {
                    const uint32_t slot = static_cast<uint32_t>(in.imm);
                    if (static_cast<uint64_t>(slot) + count > m_.numGlobalSlots) { Line(FailWhy("OutsideGlobals")); return; }
                    const std::string cell = "G[" + (slot ? N(slot) + " + " : "") + ix + "]";
                    const Ty t = TyOfOpnd(v);
                    Line(check + (load ? Put(v, FromSlot(cell, t), t) : GlobalStore(cell, slot, v)));
                } else {
                    const uint32_t first = f_.Indexed(at_).first;
                    const Ty t = TyOfOpnd(v);
                    Line(check + (load ? Put(v, MemLoad(first, t, ix), t) : MemStore(first, Get(v, t), t, ix)));
                }
                return;
            }
            case Op::LdIdx: case Op::StIdx: case Op::LdGIdx: case Op::StGIdx: {
                const bool load = op == Op::LdIdx || op == Op::LdGIdx, global = op == Op::LdGIdx || op == Op::StGIdx;
                const Opnd& v = load ? n.def[0] : n.use[0];
                const std::string off = Get(load ? n.use[0] : n.use[1], Ty::U64);
                const Flow::Span span = f_.Indexed(at_);
                const uint64_t room = global ? m_.numGlobalSlots : fi_.numRegs;
                if (span.first >= room) { Line(FailWhy(global ? "OutsideGlobals" : "OutsideStack")); return; }
                const std::string check = span.checked ? std::string() : "if (" + off + " >= " + N(room - span.first) + "u) " + FailWhy(global ? "OutsideGlobals" : "OutsideStack") + " ";
                const Ty t = TyOfOpnd(v);
                if (global) {
                    const std::string cell = "G[" + (span.first ? N(span.first) + " + " : "") + off + "]";
                    Line(check + (load ? Put(v, FromSlot(cell, t), t) : GlobalStore(cell, span.first, v)));
                } else {
                    Line(check + (load ? Put(v, MemLoad(span.first, t, off), t) : MemStore(span.first, Get(v, t), t, off)));
                }
                return;
            }

            // ---- dynamic arrays
            case Op::ArrGet: case Op::ArrPut: case Op::ArrLdF: case Op::ArrStF: case Op::ArrLdN: case Op::ArrStN: case Op::ArrOff: {
                const bool load = op == Op::ArrGet || op == Op::ArrLdF || op == Op::ArrLdN || op == Op::ArrOff;
                const uint32_t stride = op == Op::ArrGet || op == Op::ArrPut ? 1u : op == Op::ArrLdF || op == Op::ArrStF ? static_cast<uint32_t>(in.imm) >> 16 : static_cast<uint32_t>(in.imm);
                const uint32_t field = op == Op::ArrLdF || op == Op::ArrStF ? static_cast<uint32_t>(in.imm) & 0xFFFFu : 0u;
                const size_t values = load ? 0 : op == Op::ArrStN ? stride : 1;
                const Opnd& array = n.use[values];
                const std::string h = Get(array, Ty::Raw), ix = Get(n.use[values + 1], Ty::U64);
                const std::string bad = Fail("FaultArray(e, " + at + ", fuel, " + h + ", " + ix + ", " + N(stride) + ")");
                const TypeId elem = f_.ElemType(array);
                if (op == Op::ArrOff && (elem == 0 || m_.types.Slots(elem) != stride)) {
                    Line("{ uint64_t t_; if (!ArrayLength(e, " + h + ", t_)) " + FailPending() + " if (" + ix + " >= t_) " + bad + " " + Put(n.def[0], Pos(ix, stride, 0), Ty::U64) + " }");
                    return;
                }
                if (elem == 0 || m_.types.Slots(elem) != stride) {   // elements of unknown type
                    std::string s;
                    if (load) {
                        s = "uint64_t i_ = " + ix + ", h_ = " + h + ", t_;";
                        for (size_t j = 0; j < n.def.size(); ++j) s += " if (!ElemGet(e, h_, i_, " + N(stride) + ", " + N(field + j) + ", t_)) " + Fail("FaultArray(e, " + at + ", fuel, h_, i_, " + N(stride) + ")") + " " + Put(n.def[j], "t_", Ty::Ref);
                    } else {
                        for (size_t j = 0; j < values; ++j) { const Ty t = TyOfOpnd(n.use[j]); s += " if (!ElemSet(e, " + h + ", " + ix + ", " + N(stride) + ", " + N(field + j) + ", Bits(" + Get(n.use[j], t) + "))) " + bad; }
                    }
                    Line("{ " + s + " }");
                    return;
                }
                const std::vector<Leaf> leaves = SlotLeaves(m_.types, elem);
                std::string pre;
                const std::string v = ViewOf(n, elem, array, stride, pre);
                std::string s = pre + "if (" + ix + " >= " + v + ".n) " + bad;
                if (op == Op::ArrOff) s += " " + Put(n.def[0], Pos(ix, stride, 0), Ty::U64);
                else if (load) {
                    bool clobbers = false;   // an element register may be the index register: read the index first
                    for (size_t j = 0; j + 1 < n.def.size(); ++j) if (n.def[j].web >= 0 ? n.def[j].web == n.use[1].web : n.def[j].reg == n.use[1].reg) clobbers = true;
                    const std::string index = clobbers ? std::string("i_") : ix;
                    if (clobbers) s += " const uint64_t i_ = " + ix + ";";
                    for (size_t j = 0; j < n.def.size(); ++j) s += " " + ElemLoad(v, Pos(index, stride, static_cast<uint32_t>(field + j)), elem, leaves[field + j], n.def[j]);
                } else {
                    for (size_t j = 0; j < values; ++j) s += " " + ElemStore(v, Pos(ix, stride, static_cast<uint32_t>(field + j)), elem, leaves[field + j], n.use[j]);
                }
                Line("{ " + s + " }");
                return;
            }
            case Op::ArrLd: case Op::ArrSt: {   // by slot: a fixed-size array inside an element
                const bool load = op == Op::ArrLd;
                const Opnd& array = n.use[load ? 0 : 1];
                const std::string h = Get(array, Ty::Raw), off = Get(n.use[load ? 1 : 2], Ty::U64);
                const std::string bad = Fail("FaultArray(e, " + at + ", fuel, " + h + ", " + off + ", 0)");
                const uint32_t k = static_cast<uint32_t>(in.imm);
                const TypeId elem = f_.ElemType(array);
                const std::vector<Leaf> leaves = elem ? SlotLeaves(m_.types, elem) : std::vector<Leaf>();
                if (k >= leaves.size()) {
                    if (load) Line("{ uint64_t t_; if (!ElemGet(e, " + h + ", " + off + ", 0, " + N(k) + ", t_)) " + bad + " " + Put(n.def[0], "t_", Ty::Ref) + " }");
                    else Line("if (!ElemSet(e, " + h + ", " + off + ", 0, " + N(k) + ", Bits(" + Get(n.use[0], TyOfOpnd(n.use[0])) + "))) " + bad);
                    return;
                }
                const std::string pos = k ? off + " + " + N(k) : off;
                std::string pre;
                const std::string v = ViewOf(n, elem, array, 0, pre);
                Line("{ " + pre + "if (" + off + " > 0xFFFFFFFFull || " + pos + " >= " + v + ".n) " + bad + " " + (load ? ElemLoad(v, pos, elem, leaves[k], n.def[0]) : ElemStore(v, pos, elem, leaves[k], n.use[0])) + " }");
                return;
            }
            case Op::ArrLen: {
                const std::string h = Get(n.use[0], Ty::Raw);
                if (n.view >= 0) {   // a view of length 0 may stand for an invalid handle
                    const std::string v = "v" + N(static_cast<uint64_t>(n.view));
                    Line("{ " + (n.loadView ? LoadViewText(n.view) + " " : std::string()) + "uint64_t t_ = " + v + ".n; if (t_ == 0 && !ArrayLength(e, " + h + ", t_)) " + FailPending() + " " + Put(n.def[0], "t_", Ty::U64) + " }");
                } else {
                    Line("{ uint64_t t_; if (!ArrayLength(e, " + h + ", t_)) " + FailPending() + " " + Put(n.def[0], "t_", Ty::U64) + " }");
                }
                return;
            }
            case Op::ArrAdd: {
                std::string values, slots;
                const TypeId elem = f_.ElemType(n.use[0]);
                const std::vector<Leaf> leaves = elem ? SlotLeaves(m_.types, elem) : std::vector<Leaf>();
                const bool known = leaves.size() + 1 == n.use.size();
                for (size_t i = 1; i < n.use.size(); ++i) {
                    const Ty t = TyOfOpnd(n.use[i]), lt = known && leaves[i - 1].ty != Ty::None ? leaves[i - 1].ty : Ty::Raw;
                    values += ", " + Get(n.use[i], lt);
                    slots += (i > 1 ? ", " : "") + std::string("ToS(") + Get(n.use[i], t) + ")";
                }
                const std::string h = Get(n.use[0], Ty::Raw);
                const bool same = n.use[0].web >= 0 && n.use[0].web == n.def[0].web;
                Line("if (!ArrayPush<" + N(known ? Width(elem) : 8) + ">(e, " + h + values + ")) { " + SetHome(n.use[0]) + "const Slot t_[] = {" + slots + "}; if (!ArrayAdd(e, &" + Home(in.a) + ", t_, " + std::to_string(in.imm) + ")) " + FailPending() + " " +
                     Put(n.def[0], Home(in.a) + ".bits", Ty::Ref) + " }" + (same || n.def[0].web < 0 ? "" : " else { " + Put(n.def[0], h, Ty::Ref) + " }"));
                return;
            }
            case Op::ArrResize:
                Line("{ " + SetHome(n.use[0]) + "if (!ArrayResize(e, &" + Home(in.a) + ", " + Get(n.use[1], Ty::I64) + ", " + std::to_string(in.imm) + ")) " + FailPending() + " " + Put(n.def[0], Home(in.a) + ".bits", Ty::Ref) + " }");
                return;
            case Op::ArrReserve: Line("if (!ArrayReserve(e, " + Get(n.use[0], Ty::Raw) + ", " + Get(n.use[1], Ty::I64) + ", " + std::to_string(in.imm) + ")) " + FailPending()); return;
            case Op::ArrRemove: Line("if (!ArrayRemoveAt(e, " + Get(n.use[0], Ty::Raw) + ", " + Get(n.use[1], Ty::U64) + ")) " + FailPending()); return;
            case Op::ArrClear: Line("if (!ArrayClear(e, " + Get(n.use[0], Ty::Raw) + ")) " + FailPending()); return;
            case Op::ArrCopy: Line("{ uint64_t t_; if (!ArrayCopy(e, " + Get(n.use[0], Ty::Raw) + ", t_)) " + FailPending() + " " + Put(n.def[0], "t_", Ty::Ref) + " }"); return;
            case Op::ArrFree: Line("ArrayFree(e, " + Get(n.use[0], Ty::Raw) + "); " + Put(n.def[0], Lit(0, TyOfOpnd(n.def[0])), TyOfOpnd(n.def[0]))); return;
            case Op::ArrAlgo: Line("{ " + StoreUses(n) + "if (!ArrayAlgo(e, " + at + ", base)) " + FailPending() + " " + LoadDefs(n) + "}"); return;
            case Op::SpanIdx: {
                const std::string ix = Get(n.use[3], Ty::U64), len = Get(n.use[2], Ty::U64);
                Line("if (" + ix + " >= " + len + ") " + Fail("FaultIndex(e, " + at + ", fuel, " + ix + ", " + len + ", \"span\")") + " " + Put(n.def[0], Get(n.use[1], Ty::U64) + " + " + ix, Ty::U64));
                return;
            }
            case Op::SpanFill: case Op::SpanCopy: case Op::SpanSlice: case Op::Spawn: case Op::StartNative: case Op::CancelAll: case Op::AwaitTime: case Op::AwaitFrames: case Op::AwaitTask:
            case Op::AwaitCall: case Op::AwaitAny: Step(n); return;
            default: break;
        }
        Arithmetic(n);
    }

    void Constant(const Node& n, uint64_t bits) { const Ty t = TyOfOpnd(n.def[0]); Line(Put(n.def[0], Lit(bits, t), t)); }
    std::string SetHome(const Opnd& o) const { return Home(o.reg) + ".bits = " + Get(o, Ty::Raw) + "; "; }
    std::string GlobalStore(const std::string& cell, uint32_t slot, const Opnd& v) const {
        const Ty t = TyOfOpnd(v);
        const bool same = slot < mi_.globals.size() && mi_.globals[slot].ty == t;   // the slot always holds this type
        return Is64(t) ? cell + ".bits = " + Get(v, t) + ";" : std::string(same ? "StSame(" : "St(") + cell + ", " + Get(v, t) + ");";
    }

    void Convert(const Node& n, Ty from, Ty to) {
        const std::string x = Get(n.use[0], from);
        const bool widens = (IsInt(from) && IsFloat(to)) || (from == Ty::F32 && to == Ty::F64) || from == to ||
                            (IsInt(from) && IsInt(to) && IsSigned(from) == IsSigned(to) && Size(from) <= Size(to)) || (IsInt(from) && IsInt(to) && !IsSigned(from) && Size(from) < Size(to));
        if (widens) { Line(Put(n.def[0], from == to ? x : std::string(Cpp(to)) + "(" + x + ")", to)); return; }
        Line("{ " + Into(n.def[0], to, [&](const std::string& d) {
            return "if (CvtBad<" + std::string(Cpp(from)) + ", " + Cpp(to) + ">(" + x + ", " + d + ")) " + Fail("FaultConvert(e, " + N(pc_) + ", fuel, " + N(static_cast<uint32_t>(to)) + ")");
        }) + " }");
    }
    static int Size(Ty t) { return t == Ty::F32 ? 4 : t == Ty::F64 ? 8 : 1 << ((static_cast<int>(t) - static_cast<int>(Ty::I8)) & 3); }

    void Arithmetic(const Node& n) {
        const Instr& in = n.in;
        Ty k;
        auto checked = [&](const char* fn, const std::string& args, const char* why) {
            Line("{ " + Into(n.def[0], k, [&](const std::string& d) { return std::string("if (") + fn + "<" + Cpp(k) + ">(" + args + ", " + d + ")) " + FailWhy(why); }) + " }");
        };
        auto two = [&] { return Get(n.use[0], k) + ", " + Get(n.use[1], k); };
        auto ops = std::string("IntOps<");
        static const struct { Op first; const char* fn; const char* sym; const char* why; } kBin[] = {
            {Op::Add_I8, "AddOv", "+", "Add"}, {Op::Sub_I8, "SubOv", "-", "Sub"}, {Op::Mul_I8, "MulOv", "*", "Mul"}};
        for (const auto& b : kBin) {
            if (!InFamily(in.op, b.first, k)) continue;
            if (IsFloat(k)) Line(Put(n.def[0], Get(n.use[0], k) + " " + b.sym + " " + Get(n.use[1], k), k));
            else checked(b.fn, two(), b.why);
            return;
        }
        if (InFamily(in.op, Op::Div_I8, k)) {
            if (IsFloat(k)) { Line(Put(n.def[0], Get(n.use[0], k) + " / " + Get(n.use[1], k), k)); return; }
            Line("if (" + Get(n.use[1], k) + " == 0) " + FailWhy("DivZero"));
            checked("DivOv", two(), "Div");
            return;
        }
        if (InFamily(in.op, Op::Mod_I8, k)) {
            Line("if (" + Get(n.use[1], k) + " == 0) " + FailWhy("ModZero"));
            Line(Put(n.def[0], ops + Cpp(k) + ">::Mod(" + two() + ")", k));
            return;
        }
        if (InFamily(in.op, Op::Neg_I8, k)) {
            if (IsFloat(k)) Line(Put(n.def[0], "-" + Get(n.use[0], k), k)); else checked("NegOv", Get(n.use[0], k), "Neg");
            return;
        }
        if (InFamily(in.op, Op::BNot_I8, k)) { Line(Put(n.def[0], ops + Cpp(k) + ">::BNot(" + Get(n.use[0], k) + ")", k)); return; }
        if (InFamily(in.op, Op::Shl_I8, k) || InFamily(in.op, Op::Shr_I8, k)) {
            const bool left = InFamily(in.op, Op::Shl_I8, k);
            if (!left) (void)InFamily(in.op, Op::Shr_I8, k);
            const std::string c = Get(n.use[1], Ty::U64);
            Line("if (" + c + " >= " + N(static_cast<uint64_t>(Size(k)) * 8) + "u) " + FailWhy("Shift") + " " + Put(n.def[0], ops + Cpp(k) + (left ? ">::Shl(" : ">::Shr(") + Get(n.use[0], k) + ", int(" + c + "))", k));
            return;
        }
        static const struct { Op first; const char* sym; } kCmp[] = {{Op::Eq_I8, "=="}, {Op::Ne_I8, "!="}, {Op::Lt_I8, "<"}, {Op::Le_I8, "<="}};
        for (const auto& c : kCmp) {
            if (!InFamily(in.op, c.first, k)) continue;
            Line(Put(n.def[0], "(" + Compare(n, c.sym, k, c.first == Op::Eq_I8 || c.first == Op::Ne_I8) + ")", Ty::Bool));
            return;
        }
        static const struct { Op first; const char* sym; bool negate; } kJump[] = {{Op::JEq_I8, "==", false}, {Op::JNe_I8, "!=", false}, {Op::JLt_I8, "<", false}, {Op::JLe_I8, "<=", false}, {Op::JNLt_I8, "<", true}, {Op::JNLe_I8, "<=", true}};
        for (const auto& j : kJump) {
            if (!InFamily(in.op, j.first, k)) continue;
            const std::string c = Compare(n, j.sym, k, j.first == Op::JEq_I8 || j.first == Op::JNe_I8);
            Branch(in, j.negate ? "!(" + c + ")" : c);
            return;
        }
        if (InFamily(in.op, Op::AddK_I8, k)) { checked("AddKOv", Get(n.use[0], k) + ", " + std::to_string(in.imm), "AddK"); return; }
        if (InFamily(in.op, Op::MulK_I8, k)) { checked("MulOv", Get(n.use[0], k) + ", " + Cpp(k) + "(" + std::to_string(in.imm) + ")", "Mul"); return; }
        if (InFamily(in.op, Op::DivK_I8, k) || InFamily(in.op, Op::ModK_I8, k)) {
            const bool div = InFamily(in.op, Op::DivK_I8, k);
            if (!div) (void)InFamily(in.op, Op::ModK_I8, k);
            Line(Put(n.def[0], std::string(Cpp(k)) + "(" + Get(n.use[0], k) + (div ? " / " : " % ") + Cpp(k) + "(" + std::to_string(in.imm) + "))", k));
            return;
        }
        if (InFamily(in.op, Op::IncJLt_I8, k)) {
            checked("AddKOv", Get(n.use[0], k) + ", 1", "Counter");
            Branch(in, Get(n.def[0], k) + " < " + Get(n.use[1], k));
            return;
        }
        Line(Fail("FaultAt(e, " + N(pc_) + ", fuel, Why::RanOff)"));   // not a valid opcode: the verifier does not let it through
    }
    // Comparison of two operands of numeric kind k. Integer equality compares whole slots (bool, enums and handles use these opcodes too).
    std::string Compare(const Node& n, const char* sym, Ty k, bool equality) const {
        Ty t = k;
        if (equality && !IsFloat(k)) {
            const Ty x = TyOfOpnd(n.use[0]), y = TyOfOpnd(n.use[1]);
            t = x == y ? x : x == k || y == k ? k : Ty::U64;
            if (IsFloat(t)) t = Ty::U64;
        }
        return Get(n.use[0], t) + " " + sym + " " + Get(n.use[1], t);
    }

    const GenerateInput& gi_;
    const ModuleInfo& mi_;
    const Module& m_;
    uint32_t index_;
    const FunctionInfo& fi_;
    const FuncSig& sig_;
    const bool framed_;
    const std::vector<std::string>& lines_;
    Flow f_;
    std::string o_;
    std::set<uint32_t> outlined_, bound_;
    size_t block_ = 0, at_ = 0;
    uint32_t pc_ = 0;
    uint32_t lastLine_ = 0xFFFFFFFFu;
    uint16_t lastFile_ = 0xFFFFu;
    bool stepped_ = false;
};

}  // namespace
}  // namespace gen

namespace detail {

// C++ for every function of the module that can run natively. `bodies` receives the entry functions the interpreter and the host call.
std::string EmitNativeFunctions(const GenerateInput& in, const std::string& symbolPrefix, std::vector<EmittedBody>& bodies, GenerateStats& stats) {
    using namespace gen;
    std::vector<std::string> lines;
    {
        std::string cur;
        for (const char ch : in.sourceText) {   // lines as the lexer counts them: split at '\n' (a CR before it is not part of the line)
            if (ch == '\n') { lines.push_back(cur); cur.clear(); }
            else if (ch != '\r') cur += ch;
        }
        lines.push_back(cur);
    }
    const Module& m = *in.module;
    ModuleInfo mi(m, in.registry);
    std::vector<uint32_t> fns;
    bool outParams = false;
    for (uint32_t f = 0; f < m.functions.size(); ++f) {
        if (mi.funcs[f].native) fns.push_back(f);
        for (const Leaf& l : mi.funcs[f].rets) if (l.ty == Ty::None) outParams = true;
    }
    if (fns.empty()) return std::string();
    if (outParams) {   // by-reference parameters handed back have no declared type: take it from the functions that return them
        for (int round = 0; round < 4; ++round) {
            bool changed = false;
            for (const uint32_t f : fns) {
                Flow flow(mi, f);
                flow.Analyze();
                for (size_t i = 0; i < mi.funcs[f].rets.size(); ++i) {
                    Leaf& l = mi.funcs[f].rets[i];
                    if ((i >= mi.funcs[f].declaredRets || l.ty == Ty::None) && l.ty != JoinTy(l.ty, flow.returned[i])) { l.ty = JoinTy(l.ty, flow.returned[i]); changed = true; }
                }
            }
            if (!changed) break;
        }
        for (FuncSig& s : mi.funcs) for (Leaf& l : s.rets) if (l.ty == Ty::None) l.ty = Ty::Ref;
    }

    std::string code;
    std::set<uint32_t> outlined;
    for (const uint32_t f : fns) {
        FunctionEmitter em(in, mi, f, lines);
        em.TheFlow().Analyze();
        GenerateStats local;
        code += em.Emit(local);
        stats.nativeInstructions += local.nativeInstructions;
        stats.steppedInstructions += local.steppedInstructions;
        ++stats.nativeFunctions;
        outlined.insert(em.Outlined().begin(), em.Outlined().end());
    }

    std::string o = "namespace " + symbolPrefix + "_code {   // the script's functions: fN is function N of the module\nusing namespace ::rscript::aot;\n\n";
    for (uint32_t f = 0; f < m.functions.size(); ++f) {   // results: the budget left, then the returned slots
        const FuncSig& s = mi.funcs[f];
        if (!s.direct && !outlined.count(f)) continue;
        o += "struct f" + std::to_string(f) + "_r { int64_t fuel;";
        for (size_t i = 0; i < s.rets.size(); ++i) o += std::string(" ") + Cpp(s.rets[i].ty) + " r" + std::to_string(i) + ";";
        o += " };\n";
    }
    for (const uint32_t f : fns) {
        if (mi.funcs[f].direct) o += FunctionEmitter::Signature(mi, f, false, nullptr) + ";\n";
        else o += FunctionEmitter::FramedSignature(f) + ";\n";
    }
    o += "\n";
    for (const uint32_t f : outlined) {   // the calls that cannot be C++ calls: no budget left, too deep, or an interpreted callee
        const FuncSig& s = mi.funcs[f];
        const std::string n = std::to_string(f);
        std::string params, slots;
        for (size_t i = 0; i < s.params.size(); ++i) { params += std::string(", ") + Cpp(s.params[i].ty) + " a" + std::to_string(i); slots += (i ? ", ToS(a" : "ToS(a") + std::to_string(i) + ")"; }
        o += "RS_AOT_COLD f" + n + "_r f" + n + "_out(Env& e, int32_t d, int64_t fuel, uint32_t pc" + params + ") {\n";
        o += "    const Slot a_[" + std::to_string(s.params.size() + 1) + "] = {" + slots + "};\n    Slot o_[" + std::to_string(s.rets.size() + 1) + "];\n    f" + n + "_r r{};\n";
        o += "    r.fuel = CallOut(e, " + n + ", pc, fuel, d, a_, " + std::to_string(s.params.size()) + ", o_, " + std::to_string(s.rets.size()) + ");\n";
        for (size_t i = 0; i < s.rets.size(); ++i) o += "    r.r" + std::to_string(i) + " = From<" + Cpp(s.rets[i].ty) + ">(o_[" + std::to_string(i) + "].bits);\n";
        o += "    return r;\n}\n";
    }
    if (!outlined.empty()) o += "\n";
    o += code;

    o += "// ---- entries: called by the interpreter and the host, with the arguments in the frame\n";
    for (const uint32_t f : fns) {
        const FuncSig& s = mi.funcs[f];
        const std::string n = std::to_string(f), sym = symbolPrefix + "_code::e" + n;
        o += "RunStatus e" + n + "(Env& e) {\n    const Entry en(e);\n";
        if (!s.direct) {
            o += "    const int64_t fuel = f" + n + "(e, en.depth, en.fuel, e.ctx.frames.back().pc);\n    if (fuel < 0) return LeaveFault(e);   // a fault, or suspended\n";
            o += std::string("    return Done(e, fuel, ") + (s.rets.empty() ? "Slot()" : "e.S[en.base]") + ");\n}\n";
        } else {
            o += "    const Slot* const R = e.S + en.base;\n";
            std::string args;
            for (size_t i = 0; i < s.params.size(); ++i) args += std::string(", From<") + Cpp(s.params[i].ty) + ">(R[" + std::to_string(i) + "].bits)";
            if (s.params.empty()) o += "    (void)R;\n";
            o += "    const f" + n + "_r c = f" + n + "(e, en.depth, en.fuel" + args + ");\n    if (c.fuel < 0) return LeaveFault(e);\n";
            for (size_t i = 0; i < s.rets.size(); ++i) o += "    e.S[en.base + " + std::to_string(i) + "] = ToS(c.r" + std::to_string(i) + ");\n";
            o += std::string("    return Done(e, c.fuel, ") + (s.rets.empty() ? "Slot()" : "e.S[en.base]") + ");\n}\n";
        }
        bodies.push_back({f, sym, !mi.funcs[f].owner});
    }
    o += "}  // namespace " + symbolPrefix + "_code\n\n";
    return o;
}

}  // namespace detail
}  // namespace rscript::aot
