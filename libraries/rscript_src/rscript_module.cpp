// rscript_module.cpp - module (de)serialization, structural verifier, disassembler.
//
// File layout (all integers little-endian, written byte by byte; independent of host layout):
//   "RSMD" | u32 formatVersion | sections... | u64 checksum(all preceding bytes)
// Each section: u32 tag | u32 payloadLength | payload.
#ifndef RSCRIPT_INTERNAL
#define RSCRIPT_INTERNAL
#endif
#include "../rscript.h"

#include <cstdio>

namespace rscript {

namespace {

enum SectionTag : uint32_t {
    kSecMeta = 1, kSecTypes, kSecStrings, kSecConsts, kSecNatives, kSecExterns, kSecGlobals, kSecFuncs, kSecCode,
    kSecDebug, kSecDeps
};

class ByteWriter {
public:
    std::vector<uint8_t> buf;
    void U8(uint8_t v) { buf.push_back(v); }
    void U16(uint16_t v) { U8(static_cast<uint8_t>(v)); U8(static_cast<uint8_t>(v >> 8)); }
    void U32(uint32_t v) { for (int i = 0; i < 4; ++i) U8(static_cast<uint8_t>(v >> (8 * i))); }
    void U64(uint64_t v) { for (int i = 0; i < 8; ++i) U8(static_cast<uint8_t>(v >> (8 * i))); }
    void I32(int32_t v) { U32(static_cast<uint32_t>(v)); }
    void I64(int64_t v) { U64(static_cast<uint64_t>(v)); }
    void F64(double v) { uint64_t b; std::memcpy(&b, &v, 8); U64(b); }
    void Str(const std::string& s) { U32(static_cast<uint32_t>(s.size())); buf.insert(buf.end(), s.begin(), s.end()); }
    size_t BeginSection(uint32_t tag) { U32(tag); size_t at = buf.size(); U32(0); return at; }
    void EndSection(size_t lenPos) {
        uint32_t len = static_cast<uint32_t>(buf.size() - lenPos - 4);
        for (int i = 0; i < 4; ++i) buf[lenPos + static_cast<size_t>(i)] = static_cast<uint8_t>(len >> (8 * i));
    }
};

class ByteReader {
public:
    ByteReader(const uint8_t* d, size_t n) : p_(d), n_(n) {}
    bool ok = true;
    size_t Remaining() const { return n_ - pos_; }
    size_t Pos() const { return pos_; }
    bool Need(size_t k) { if (!ok || n_ - pos_ < k) { ok = false; return false; } return true; }
    uint8_t U8() { if (!Need(1)) return 0; return p_[pos_++]; }
    uint16_t U16() { uint16_t a = U8(); uint16_t b = U8(); return static_cast<uint16_t>(a | (b << 8)); }
    uint32_t U32() { uint32_t v = 0; for (int i = 0; i < 4; ++i) v |= static_cast<uint32_t>(U8()) << (8 * i); return v; }
    uint64_t U64() { uint64_t v = 0; for (int i = 0; i < 8; ++i) v |= static_cast<uint64_t>(U8()) << (8 * i); return v; }
    int32_t I32() { return static_cast<int32_t>(U32()); }
    int64_t I64() { return static_cast<int64_t>(U64()); }
    double F64() { uint64_t b = U64(); double v; std::memcpy(&v, &b, 8); return v; }
    std::string Str() {
        uint32_t len = U32();
        if (!Need(len)) return std::string();
        std::string s(reinterpret_cast<const char*>(p_ + pos_), len);
        pos_ += len;
        return s;
    }
    // Validates that `count` elements of at least `minBytes` each could still fit; protects against huge allocations.
    bool Count(uint32_t count, size_t minBytes) {
        if (!ok) return false;
        if (minBytes != 0 && static_cast<uint64_t>(count) * minBytes > Remaining()) { ok = false; return false; }
        return true;
    }
private:
    const uint8_t* p_;
    size_t n_;
    size_t pos_ = 0;
};

constexpr char kMagic[4] = {'R', 'S', 'M', 'D'};

void WriteType(ByteWriter& w, const TypeDesc& t) {
    w.U8(static_cast<uint8_t>(t.kind));
    w.U8(t.bits);
    w.Str(t.name);
    w.U32(t.elem);
    w.U32(t.underlying);
    w.U8(static_cast<uint8_t>((t.flags ? 1 : 0) | (t.persistable ? 2 : 0) | (t.sendable ? 4 : 0)));
    w.U32(static_cast<uint32_t>(t.enumerators.size()));
    for (const auto& e : t.enumerators) { w.Str(e.name); w.I64(e.value); }
    w.U32(t.slots);
    w.U32(t.count);
    w.U32(t.base);
    w.U32(static_cast<uint32_t>(t.fields.size()));
    for (const auto& f : t.fields) { w.Str(f.name); w.U32(f.type); w.U32(f.slot); }
}

}  // namespace

bool SerializeModule(const Module& m, std::vector<uint8_t>& out) {
    ByteWriter w;
    for (char c : kMagic) w.U8(static_cast<uint8_t>(c));
    w.U32(kBytecodeFormatVersion);

    size_t s = w.BeginSection(kSecMeta);
    w.Str(m.moduleId);
    w.U32(m.scriptStateVersion);
    w.U64(m.sourceHash);
    w.U64(m.registrySignature);
    w.U32(m.numGlobalSlots);
    w.I32(m.initFunction);
    w.EndSection(s);

    s = w.BeginSection(kSecTypes);
    w.U32(static_cast<uint32_t>(m.types.types.size()));
    for (const auto& t : m.types.types) WriteType(w, t);
    w.EndSection(s);

    s = w.BeginSection(kSecStrings);
    w.U32(static_cast<uint32_t>(m.strings.size()));
    for (const auto& str : m.strings) w.Str(str);
    w.EndSection(s);

    s = w.BeginSection(kSecConsts);
    w.U32(static_cast<uint32_t>(m.constants.size()));
    for (uint64_t c : m.constants) w.U64(c);
    w.EndSection(s);

    s = w.BeginSection(kSecNatives);
    w.U32(static_cast<uint32_t>(m.natives.size()));
    for (const auto& n : m.natives) { w.Str(n.name); w.Str(n.signature); w.U8(n.async ? 1 : 0); }
    w.EndSection(s);

    s = w.BeginSection(kSecExterns);
    w.U32(static_cast<uint32_t>(m.externs.size()));
    for (const auto& e : m.externs) { w.Str(e.name); w.U32(e.type); w.U8(e.writable ? 1 : 0); }
    w.EndSection(s);

    s = w.BeginSection(kSecGlobals);
    w.U32(static_cast<uint32_t>(m.globals.size()));
    for (const auto& g : m.globals) {
        w.Str(g.name); w.Str(g.stableId); w.U32(g.type); w.U32(g.flags); w.U32(g.slot);
        w.Str(g.category); w.Str(g.tooltip); w.U8(g.hasRange ? 1 : 0); w.F64(g.rangeMin); w.F64(g.rangeMax);
    }
    w.EndSection(s);

    s = w.BeginSection(kSecFuncs);
    w.U32(static_cast<uint32_t>(m.functions.size()));
    for (const auto& f : m.functions) {
        w.Str(f.name); w.Str(f.stableId);
        w.U32(static_cast<uint32_t>(f.params.size()));
        for (TypeId t : f.params) w.U32(t);
        for (const auto& n : f.paramNames) w.Str(n);
        w.U32(static_cast<uint32_t>(f.declParams.size()));
        for (TypeId t : f.declParams) w.U32(t);
        for (const auto& n : f.declParamNames) w.Str(n);
        w.U32(f.ret); w.U32(f.flags); w.U32(f.outSlots); w.U32(f.codeStart); w.U32(f.codeEnd); w.U32(f.numRegs); w.U32(f.fileIndex);
        w.U32(static_cast<uint32_t>(f.resumes.size()));
        for (const auto& r : f.resumes) {
            w.Str(r.id); w.U8(r.explicitLabel ? 1 : 0); w.U32(r.pc); w.U16(r.dst); w.U8(r.hasDst ? 1 : 0);
            w.U8(static_cast<uint8_t>(r.wait)); w.U32(r.resultType); w.U16(r.anyBase); w.U16(r.anyCount);
            w.U32(static_cast<uint32_t>(r.live.size()));
            for (const auto& l : r.live) { w.U16(l.reg); w.U32(l.type); w.Str(l.id); }
        }
        w.U32(static_cast<uint32_t>(f.cleanups.size()));
        for (const auto& c : f.cleanups) { w.Str(c.id); w.U32(c.pc); }
    }
    w.EndSection(s);

    s = w.BeginSection(kSecCode);
    w.U32(static_cast<uint32_t>(m.code.size()));
    for (const auto& in : m.code) { w.U16(in.op); w.U16(in.a); w.U16(in.b); w.U16(in.c); w.I32(in.imm); }
    w.EndSection(s);

    s = w.BeginSection(kSecDebug);
    bool dbg = m.dbgLine.size() == m.code.size() && m.dbgFile.size() == m.code.size() && m.dbgCol.size() == m.code.size() && !m.code.empty();
    w.U8(dbg ? 1 : 0);
    w.U32(static_cast<uint32_t>(m.files.size()));
    for (const auto& f : m.files) w.Str(f);
    if (dbg) for (size_t i = 0; i < m.code.size(); ++i) { w.U16(m.dbgFile[i]); w.U32(m.dbgLine[i]); w.U16(m.dbgCol[i]); }
    w.EndSection(s);

    s = w.BeginSection(kSecDeps);
    w.U32(static_cast<uint32_t>(m.dependencies.size()));
    for (const auto& d : m.dependencies) { w.Str(d.path); w.U64(d.hash); }
    w.EndSection(s);

    w.U64(HashBytes(w.buf.data(), w.buf.size()));
    out = std::move(w.buf);
    return true;
}

namespace {

void Fail(std::vector<Diagnostic>& errs, const std::string& msg, DiagCode code = DiagCode::ModuleFormat) {
    Diagnostic d;
    d.severity = Severity::Error;
    d.code = code;
    d.message = msg;
    errs.push_back(std::move(d));
}

}  // namespace

bool DeserializeModule(const uint8_t* data, size_t size, Module& m, std::vector<Diagnostic>& errors) {
    if (size < 4 + 4 + 8) { Fail(errors, "module data is too small"); return false; }
    if (std::memcmp(data, kMagic, 4) != 0) { Fail(errors, "bad module magic (not an rscript module)"); return false; }
    {
        ByteReader tail(data + size - 8, 8);
        uint64_t stored = tail.U64();
        if (stored != HashBytes(data, size - 8)) { Fail(errors, "module checksum mismatch (corrupt or truncated data)"); return false; }
    }
    ByteReader r(data + 4, size - 4 - 8);
    uint32_t version = r.U32();
    if (version != kBytecodeFormatVersion) {
        Fail(errors, "unsupported bytecode format version " + std::to_string(version) + " (expected " + std::to_string(kBytecodeFormatVersion) + ")", DiagCode::ModuleVersion);
        return false;
    }
    Module out;
    out.types.types.clear();
    bool sawMeta = false, sawTypes = false, sawFuncs = false, sawCode = false;
    while (r.ok && r.Remaining() > 0) {
        uint32_t tag = r.U32();
        uint32_t len = r.U32();
        if (!r.Need(len)) break;
        size_t start = r.Pos();
        // Parse the section from a bounded sub-reader so a bad length cannot read into the next section.
        ByteReader sec(data + 4 + start, len);
        switch (tag) {
            case kSecMeta:
                sawMeta = true;
                out.moduleId = sec.Str();
                out.scriptStateVersion = sec.U32();
                out.sourceHash = sec.U64();
                out.registrySignature = sec.U64();
                out.numGlobalSlots = sec.U32();
                out.initFunction = sec.I32();
                break;
            case kSecTypes: {
                sawTypes = true;
                uint32_t n = sec.U32();
                if (!sec.Count(n, 20)) break;
                for (uint32_t i = 0; i < n && sec.ok; ++i) {
                    TypeDesc t;
                    uint8_t k = sec.U8();
                    if (k > static_cast<uint8_t>(TypeKind::Callback)) { sec.ok = false; break; }
                    t.kind = static_cast<TypeKind>(k);
                    t.bits = sec.U8();
                    t.name = sec.Str();
                    t.elem = sec.U32();
                    t.underlying = sec.U32();
                    uint8_t fl = sec.U8();
                    t.flags = (fl & 1) != 0; t.persistable = (fl & 2) != 0; t.sendable = (fl & 4) != 0;
                    uint32_t ne = sec.U32();
                    if (!sec.Count(ne, 12)) break;
                    for (uint32_t e = 0; e < ne && sec.ok; ++e) { EnumValue ev; ev.name = sec.Str(); ev.value = sec.I64(); t.enumerators.push_back(std::move(ev)); }
                    t.slots = sec.U32();
                    t.count = sec.U32();
                    t.base = sec.U32();
                    uint32_t nf = sec.U32();
                    if (!sec.Count(nf, 12)) break;
                    for (uint32_t e = 0; e < nf && sec.ok; ++e) { StructField sf; sf.name = sec.Str(); sf.type = sec.U32(); sf.slot = sec.U32(); t.fields.push_back(std::move(sf)); }
                    out.types.types.push_back(std::move(t));
                }
                break;
            }
            case kSecStrings: {
                uint32_t n = sec.U32();
                if (!sec.Count(n, 4)) break;
                for (uint32_t i = 0; i < n && sec.ok; ++i) out.strings.push_back(sec.Str());
                break;
            }
            case kSecConsts: {
                uint32_t n = sec.U32();
                if (!sec.Count(n, 8)) break;
                for (uint32_t i = 0; i < n && sec.ok; ++i) out.constants.push_back(sec.U64());
                break;
            }
            case kSecNatives: {
                uint32_t n = sec.U32();
                if (!sec.Count(n, 8)) break;
                for (uint32_t i = 0; i < n && sec.ok; ++i) { NativeRef nr; nr.name = sec.Str(); nr.signature = sec.Str(); nr.async = sec.U8() != 0; out.natives.push_back(std::move(nr)); }
                break;
            }
            case kSecExterns: {
                uint32_t n = sec.U32();
                if (!sec.Count(n, 9)) break;
                for (uint32_t i = 0; i < n && sec.ok; ++i) { ExternRef e; e.name = sec.Str(); e.type = sec.U32(); e.writable = sec.U8() != 0; out.externs.push_back(std::move(e)); }
                break;
            }
            case kSecGlobals: {
                uint32_t n = sec.U32();
                if (!sec.Count(n, 40)) break;
                for (uint32_t i = 0; i < n && sec.ok; ++i) {
                    GlobalInfo g;
                    g.name = sec.Str(); g.stableId = sec.Str(); g.type = sec.U32(); g.flags = sec.U32(); g.slot = sec.U32();
                    g.category = sec.Str(); g.tooltip = sec.Str(); g.hasRange = sec.U8() != 0; g.rangeMin = sec.F64(); g.rangeMax = sec.F64();
                    out.globals.push_back(std::move(g));
                }
                break;
            }
            case kSecFuncs: {
                sawFuncs = true;
                uint32_t n = sec.U32();
                if (!sec.Count(n, 40)) break;
                for (uint32_t i = 0; i < n && sec.ok; ++i) {
                    FunctionInfo f;
                    f.name = sec.Str(); f.stableId = sec.Str();
                    uint32_t np = sec.U32();
                    if (!sec.Count(np, 8)) break;
                    for (uint32_t p = 0; p < np; ++p) f.params.push_back(sec.U32());
                    for (uint32_t p = 0; p < np; ++p) f.paramNames.push_back(sec.Str());
                    uint32_t nd = sec.U32();
                    if (!sec.Count(nd, 8)) break;
                    for (uint32_t p = 0; p < nd; ++p) f.declParams.push_back(sec.U32());
                    for (uint32_t p = 0; p < nd; ++p) f.declParamNames.push_back(sec.Str());
                    f.ret = sec.U32(); f.flags = sec.U32(); f.outSlots = sec.U32(); f.codeStart = sec.U32(); f.codeEnd = sec.U32();
                    f.numRegs = sec.U32(); f.fileIndex = sec.U32();
                    uint32_t nr = sec.U32();
                    if (!sec.Count(nr, 20)) break;
                    for (uint32_t k = 0; k < nr && sec.ok; ++k) {
                        ResumePoint rp;
                        rp.id = sec.Str(); rp.explicitLabel = sec.U8() != 0; rp.pc = sec.U32(); rp.dst = sec.U16();
                        rp.hasDst = sec.U8() != 0;
                        uint8_t wk = sec.U8();
                        if (wk > static_cast<uint8_t>(WaitKind::Any)) { sec.ok = false; break; }
                        rp.wait = static_cast<WaitKind>(wk);
                        rp.resultType = sec.U32();
                        rp.anyBase = sec.U16(); rp.anyCount = sec.U16();
                        uint32_t nl = sec.U32();
                        if (!sec.Count(nl, 10)) break;
                        for (uint32_t l = 0; l < nl && sec.ok; ++l) { FrameField ff; ff.reg = sec.U16(); ff.type = sec.U32(); ff.id = sec.Str(); rp.live.push_back(std::move(ff)); }
                        f.resumes.push_back(std::move(rp));
                    }
                    uint32_t nc = sec.U32();
                    if (!sec.Count(nc, 8)) break;
                    for (uint32_t c = 0; c < nc && sec.ok; ++c) { CleanupInfo ci; ci.id = sec.Str(); ci.pc = sec.U32(); f.cleanups.push_back(std::move(ci)); }
                    out.functions.push_back(std::move(f));
                }
                break;
            }
            case kSecCode: {
                sawCode = true;
                uint32_t n = sec.U32();
                if (!sec.Count(n, 12)) break;
                out.code.resize(n);
                for (uint32_t i = 0; i < n && sec.ok; ++i) {
                    Instr in;
                    in.op = sec.U16(); in.a = sec.U16(); in.b = sec.U16(); in.c = sec.U16(); in.imm = sec.I32();
                    out.code[i] = in;
                }
                break;
            }
            case kSecDebug: {
                bool dbg = sec.U8() != 0;
                uint32_t nf = sec.U32();
                if (!sec.Count(nf, 4)) break;
                for (uint32_t i = 0; i < nf && sec.ok; ++i) out.files.push_back(sec.Str());
                if (dbg) {
                    size_t n = out.code.size();
                    if (!sec.Count(static_cast<uint32_t>(n), 8)) break;
                    out.dbgFile.resize(n); out.dbgLine.resize(n); out.dbgCol.resize(n);
                    for (size_t i = 0; i < n && sec.ok; ++i) { out.dbgFile[i] = sec.U16(); out.dbgLine[i] = sec.U32(); out.dbgCol[i] = sec.U16(); }
                }
                break;
            }
            case kSecDeps: {
                uint32_t n = sec.U32();
                if (!sec.Count(n, 12)) break;
                for (uint32_t i = 0; i < n && sec.ok; ++i) { Dependency d; d.path = sec.Str(); d.hash = sec.U64(); out.dependencies.push_back(std::move(d)); }
                break;
            }
            default: break;   // unknown sections are skipped (forward compatibility within a format version)
        }
        if (!sec.ok) { Fail(errors, "malformed module section " + std::to_string(tag)); return false; }
        // advance the outer reader over the section payload
        for (uint32_t i = 0; i < len; ++i) r.U8();
    }
    if (!r.ok) { Fail(errors, "truncated module"); return false; }
    if (!sawMeta || !sawTypes || !sawFuncs || !sawCode) { Fail(errors, "module is missing required sections"); return false; }
    TypeTable builtin;
    if (out.types.types.size() < builtin.types.size()) { Fail(errors, "module type table is incomplete"); return false; }
    for (size_t i = 0; i < builtin.types.size(); ++i) {
        if (out.types.types[i].kind != builtin.types[i].kind || out.types.types[i].name != builtin.types[i].name) {
            Fail(errors, "module built-in type table does not match this runtime");
            return false;
        }
    }
    out.BuildIndex();
    m = std::move(out);
    return true;
}

// ---------------------------------------------------------------------------
// Verifier
// ---------------------------------------------------------------------------
namespace detail {

OpDesc Describe(uint16_t opv) {
    OpDesc d;
    if (opv >= static_cast<uint16_t>(Op::OpCount)) { d.valid = false; return d; }
    Op op = static_cast<Op>(opv);
    auto fam = [&](Op base) { uint16_t b = static_cast<uint16_t>(base); return opv >= b && opv < b + kNumericKinds; };
    auto kindIdx = [&](Op base) { return static_cast<uint32_t>(opv - static_cast<uint16_t>(base)); };
    auto isFloatKind = [](uint32_t k) { return k >= 8; };
    auto isUnsignedKind = [](uint32_t k) { return k >= 4 && k < 8; };
    switch (op) {
        case Op::Nop: case Op::RetV: case Op::DeferRun: case Op::DeferEnd: return d;
        case Op::Mov: d.regs = 3; return d;
        case Op::MovN: case Op::ConcatN: d.regs = 3; return d;
        case Op::LdGA: case Op::StGA: d.regs = 5; d.imm = ImmKind::Imm32; return d;
        case Op::LdRA: case Op::StRA: d.regs = 7; d.imm = ImmKind::Imm32; return d;
        case Op::VAdd: case Op::VSub: case Op::VMul: case Op::VDiv: d.regs = 7; d.imm = ImmKind::Imm32; return d;
        case Op::VAddK: case Op::VSubK: case Op::VMulK: case Op::VDivK: d.regs = 3; d.imm = ImmKind::Imm32; return d;
        case Op::LoadK: d.regs = 1; d.imm = ImmKind::Const; return d;
        case Op::LoadI: d.regs = 1; d.imm = ImmKind::Imm32; return d;
        case Op::LoadStr: d.regs = 1; d.imm = ImmKind::Str; return d;
        case Op::LoadG: case Op::StoreG: d.regs = 1; d.imm = ImmKind::Global; return d;
        case Op::LoadX: case Op::StoreX: d.regs = 1; d.imm = ImmKind::Extern; return d;
        case Op::Jmp: d.imm = ImmKind::Jump; return d;
        case Op::JmpF: case Op::JmpT: d.regs = 1; d.imm = ImmKind::Jump; return d;
        case Op::Cvt: d.regs = 3; d.imm = ImmKind::CvtPair; return d;
        case Op::BAndK: case Op::BOrK: case Op::BXorK: case Op::FAddK: case Op::FSubK: case Op::FMulK: case Op::FDivK:
            d.regs = 3; d.imm = ImmKind::Imm32; return d;
        case Op::JEqK: case Op::JNeK: case Op::JLtKS: case Op::JLeKS: case Op::JGtKS: case Op::JGeKS:
        case Op::JLtKU: case Op::JLeKU: case Op::JGtKU: case Op::JGeKU:
        case Op::FJLtK: case Op::FJLeK: case Op::FJGtK: case Op::FJGeK:
        case Op::FJNLtK: case Op::FJNLeK: case Op::FJNGtK: case Op::FJNGeK:
            d.regs = 1; d.imm = ImmKind::Jump; return d;
        case Op::BAnd: case Op::BOr: case Op::BXor: case Op::Concat: case Op::EqStr: case Op::NeStr: d.regs = 7; return d;
        case Op::Not: d.regs = 3; return d;
        case Op::Call: d.regs = 1; d.imm = ImmKind::Func; return d;
        case Op::CallN: d.regs = 1; d.imm = ImmKind::Native; return d;
        case Op::Ret: d.regs = 1; return d;
        case Op::RetN: d.regs = 1; return d;
        case Op::ArrOff: case Op::ArrLd: case Op::ArrSt: case Op::ArrGet: case Op::ArrPut:
        case Op::ArrLdF: case Op::ArrStF: case Op::ArrLdN: case Op::ArrStN: d.regs = 7; d.imm = ImmKind::Imm32; return d;
        case Op::ArrLen: case Op::ArrCopy: d.regs = 3; return d;
        case Op::SpanIdx: case Op::SpanSlice: d.regs = 7; return d;
        case Op::SpanFill: case Op::SpanCopy: d.regs = 3; d.imm = ImmKind::None; return d;
        case Op::ArrAdd: case Op::ArrRemove: case Op::ArrResize: case Op::ArrReserve: d.regs = 3; d.imm = ImmKind::Imm32; return d;
        case Op::ArrAlgo: d.regs = 3; d.imm = ImmKind::Imm32; return d;   // a = array, b = argument block; c = sub-operation | kind << 8
        case Op::ArrClear: case Op::ArrFree: d.regs = 1; return d;
        case Op::IdxMul: d.regs = 3; d.imm = ImmKind::Imm32; return d;
        case Op::LdIdx: case Op::StIdx: d.regs = 7; d.imm = ImmKind::Imm32; return d;
        case Op::LdGIdx: case Op::StGIdx: d.regs = 5; d.imm = ImmKind::Global; return d;
        case Op::Spawn: d.regs = 3; d.imm = ImmKind::Func; return d;
        case Op::StartNative: d.regs = 3; d.imm = ImmKind::Native; return d;
        case Op::AwaitTime: case Op::AwaitFrames: d.regs = 2; return d;
        case Op::AwaitTask: d.regs = 3; return d;
        case Op::AwaitCall: d.regs = 3; d.imm = ImmKind::Func; return d;
        case Op::AwaitAny: d.regs = 3; d.imm = ImmKind::Imm32; return d;
        case Op::CancelAll: d.regs = 5; return d;
        case Op::DeferPush: d.imm = ImmKind::Cleanup; return d;
        case Op::Trap: d.imm = ImmKind::Str; return d;
        default: break;
    }
    if (fam(Op::Add_I8)) { d.regs = 7; return d; }
    if (fam(Op::Sub_I8)) { d.regs = 7; return d; }
    if (fam(Op::Mul_I8)) { d.regs = 7; return d; }
    if (fam(Op::Div_I8)) { d.regs = 7; return d; }
    if (fam(Op::Mod_I8)) { d.regs = 7; d.valid = !isFloatKind(kindIdx(Op::Mod_I8)); return d; }
    if (fam(Op::Neg_I8)) { d.regs = 3; uint32_t k = kindIdx(Op::Neg_I8); d.valid = !isUnsignedKind(k); return d; }
    if (fam(Op::BNot_I8)) { d.regs = 3; d.valid = !isFloatKind(kindIdx(Op::BNot_I8)); return d; }
    if (fam(Op::Shl_I8)) { d.regs = 7; d.valid = !isFloatKind(kindIdx(Op::Shl_I8)); return d; }
    if (fam(Op::Shr_I8)) { d.regs = 7; d.valid = !isFloatKind(kindIdx(Op::Shr_I8)); return d; }
    if (fam(Op::Eq_I8) || fam(Op::Ne_I8) || fam(Op::Lt_I8) || fam(Op::Le_I8)) { d.regs = 7; return d; }
    if (fam(Op::MulK_I8)) { d.regs = 3; d.imm = ImmKind::Imm32; d.valid = !isFloatKind(kindIdx(Op::MulK_I8)); return d; }
    if (fam(Op::DivK_I8)) { d.regs = 3; d.imm = ImmKind::Imm32; d.valid = !isFloatKind(kindIdx(Op::DivK_I8)); return d; }
    if (fam(Op::ModK_I8)) { d.regs = 3; d.imm = ImmKind::Imm32; d.valid = !isFloatKind(kindIdx(Op::ModK_I8)); return d; }
    if (fam(Op::AddK_I8)) { d.regs = 3; d.imm = ImmKind::Imm32; d.valid = !isFloatKind(kindIdx(Op::AddK_I8)); return d; }
    if (fam(Op::IncJLt_I8)) { d.regs = 3; d.imm = ImmKind::Jump; d.valid = !isFloatKind(kindIdx(Op::IncJLt_I8)); return d; }
    if (fam(Op::JEq_I8) || fam(Op::JNe_I8) || fam(Op::JLt_I8) || fam(Op::JLe_I8) || fam(Op::JNLt_I8) || fam(Op::JNLe_I8)) {
        d.regs = 3; d.imm = ImmKind::Jump; return d;
    }
    d.valid = false;
    return d;
}

}  // namespace detail

using detail::ImmKind;
using detail::OpDesc;
using detail::Describe;

bool VerifyModule(const Module& m, std::vector<Diagnostic>& errors) {
    size_t before = errors.size();
    auto bad = [&](const std::string& msg) { Fail(errors, msg, DiagCode::VerifyFailed); };
    const size_t ncode = m.code.size();
    const uint32_t ntypes = static_cast<uint32_t>(m.types.types.size());
    if (!m.dbgLine.empty() && (m.dbgLine.size() != ncode || m.dbgFile.size() != ncode || m.dbgCol.size() != ncode)) bad("debug tables do not match the code size");
    for (const auto& t : m.types.types) {
        if (t.kind == TypeKind::Task && t.elem >= ntypes) bad("type '" + t.name + "' has an invalid element type");
        if (t.kind == TypeKind::Struct) {
            uint32_t sum = 0;
            for (const auto& sf : t.fields) {
                if (sf.type >= ntypes || sf.type >= static_cast<size_t>(&t - m.types.types.data()) || sf.slot != sum) { bad("struct '" + t.name + "' has an invalid field"); break; }
                sum += m.types.types[sf.type].slots;
            }
            if (t.slots != (sum == 0 ? 1u : sum)) bad("struct '" + t.name + "' has an invalid size");
        }
        if (t.kind == TypeKind::Array) {
            size_t self = static_cast<size_t>(&t - m.types.types.data());
            if (t.elem >= ntypes || t.elem >= self || t.count == 0) bad("array type '" + t.name + "' has an invalid element type");
            else if (static_cast<uint64_t>(t.count) * m.types.types[t.elem].slots != t.slots) bad("array type '" + t.name + "' has an invalid size");
        }
        if (t.kind == TypeKind::DynArray) {
            size_t self = static_cast<size_t>(&t - m.types.types.data());
            if (t.elem >= ntypes || t.elem >= self || t.slots != 1) bad("array type '" + t.name + "' has an invalid element type");
        }
        if (t.kind == TypeKind::Enum && t.underlying >= ntypes) bad("enum '" + t.name + "' has an invalid underlying type");
        if (t.kind == TypeKind::Handle && t.base != tid::Error && t.base >= ntypes) bad("handle type '" + t.name + "' has an invalid base type");
    }
    for (const auto& g : m.globals) {
        if (g.type >= ntypes) bad("global '" + g.name + "' has an invalid type");
        if (g.flags & kGlobalExtern) { if (g.slot >= m.externs.size()) bad("global '" + g.name + "' has an invalid extern index"); }
        else if (g.slot >= m.numGlobalSlots) bad("global '" + g.name + "' has an invalid storage slot");
    }
    for (const auto& e : m.externs) if (e.type >= ntypes) bad("extern '" + e.name + "' has an invalid type");
    if (m.initFunction >= static_cast<int32_t>(m.functions.size())) bad("invalid initializer function index");
    if (m.numGlobalSlots > (1u << 20)) bad("too many global slots");
    if (m.functions.size() > 65535 || m.globals.size() > (1u << 20)) bad("module is too large");
    std::set<std::string> seenIds;
    for (size_t fi = 0; fi < m.functions.size(); ++fi) {
        const FunctionInfo& f = m.functions[fi];
        const std::string fn = "function '" + f.stableId + "': ";
        if (!seenIds.insert(f.stableId).second) bad(fn + "duplicate function identity");
        if (f.codeStart > f.codeEnd || f.codeEnd > ncode) { bad(fn + "code range is out of bounds"); continue; }
        if (f.codeStart == f.codeEnd) { bad(fn + "has no code"); continue; }
        if (f.params.size() != f.paramNames.size()) bad(fn + "parameter name/type count mismatch");
        if (f.numRegs < f.params.size() || f.numRegs > 65000) bad(fn + "invalid register count");
        for (TypeId t : f.params) if (t >= ntypes) bad(fn + "invalid parameter type");
        if (f.declParams.size() != f.declParamNames.size()) bad(fn + "declared parameter name/type count mismatch");
        for (TypeId t : f.declParams) if (t >= ntypes) bad(fn + "invalid declared parameter type");
        if (f.ret >= ntypes) bad(fn + "invalid return type");
        if (!f.IsCoroutine() && !f.resumes.empty()) bad(fn + "only coroutines may have resume points");
        for (size_t ci = 0; ci < f.cleanups.size(); ++ci)
            if (f.cleanups[ci].pc < f.codeStart || f.cleanups[ci].pc >= f.codeEnd) bad(fn + "cleanup start is outside the function");
        for (const auto& rp : f.resumes) {
            if (rp.pc < f.codeStart || rp.pc > f.codeEnd) bad(fn + "resume point '" + rp.id + "' is outside the function");
            if (rp.hasDst && rp.dst >= f.numRegs) bad(fn + "resume destination register out of range");
            if (rp.resultType >= ntypes) bad(fn + "invalid resume result type");
            for (const auto& l : rp.live) {
                if (l.reg >= f.numRegs) bad(fn + "live field '" + l.id + "' register out of range");
                if (l.type >= ntypes) bad(fn + "live field '" + l.id + "' has an invalid type");
            }
        }
        // last instruction must not fall off the end
        {
            Op last = static_cast<Op>(m.code[f.codeEnd - 1].op);
            if (last != Op::Ret && last != Op::RetV && last != Op::Trap && last != Op::Jmp) bad(fn + "does not end with a terminator");
        }
        for (uint32_t pc = f.codeStart; pc < f.codeEnd; ++pc) {
            const Instr& in = m.code[pc];
            OpDesc d = Describe(in.op);
            std::string at = fn + "instruction " + std::to_string(pc) + ": ";
            if (!d.valid) { bad(at + "invalid opcode " + std::to_string(in.op)); continue; }
            if (in.op >= static_cast<uint16_t>(Op::DivK_I8) && in.op < static_cast<uint16_t>(Op::ModK_I8) + kNumericKinds) {
                static const int64_t kMax[kNumericKinds] = {127, 32767, 2147483647, 2147483647, 255, 65535, 2147483647, 2147483647, 0, 0};
                uint32_t kind = (in.op - static_cast<uint16_t>(Op::DivK_I8)) % kNumericKinds;
                if (in.imm < 1 || in.imm > kMax[kind]) bad(at + "division constant out of range");
            }
            if ((d.regs & 1) && in.a >= f.numRegs) bad(at + "register a out of range");
            if ((d.regs & 2) && in.b >= f.numRegs) bad(at + "register b out of range");
            if ((d.regs & 4) && in.c >= f.numRegs) bad(at + "register c out of range");
            switch (d.imm) {
                case ImmKind::Jump:
                    if (in.imm < static_cast<int32_t>(f.codeStart) || in.imm >= static_cast<int32_t>(f.codeEnd)) bad(at + "jump target outside the function");
                    break;
                case ImmKind::Const: if (in.imm < 0 || static_cast<size_t>(in.imm) >= m.constants.size()) bad(at + "constant index out of range"); break;
                case ImmKind::Str: if (in.imm < 0 || static_cast<size_t>(in.imm) >= m.strings.size()) bad(at + "string index out of range"); break;
                case ImmKind::Global: if (in.imm < 0 || static_cast<uint32_t>(in.imm) >= m.numGlobalSlots) bad(at + "global slot out of range"); break;
                case ImmKind::Extern: if (in.imm < 0 || static_cast<size_t>(in.imm) >= m.externs.size()) bad(at + "extern index out of range"); break;
                case ImmKind::Native:
                    if (in.imm < 0 || static_cast<size_t>(in.imm) >= m.natives.size()) bad(at + "native index out of range");
                    else {
                        const Op nop = static_cast<Op>(in.op);
                        if (nop == Op::StartNative && !m.natives[static_cast<size_t>(in.imm)].async) bad(at + "StartNative target is not an async native");
                        if (nop == Op::CallN && m.natives[static_cast<size_t>(in.imm)].async) bad(at + "an async native cannot be called synchronously");
                    }
                    break;
                case ImmKind::Cleanup: if (in.imm < 0 || static_cast<size_t>(in.imm) >= f.cleanups.size()) bad(at + "cleanup index out of range"); break;
                case ImmKind::CvtPair: {
                    uint32_t s = static_cast<uint32_t>(in.imm) >> 8, t = static_cast<uint32_t>(in.imm) & 0xFF;
                    if (s < tid::I8 || s > tid::F64 || t < tid::I8 || t > tid::F64) bad(at + "invalid conversion types");
                    break;
                }
                case ImmKind::Func: {
                    if (in.imm < 0 || static_cast<size_t>(in.imm) >= m.functions.size()) { bad(at + "function index out of range"); break; }
                    const FunctionInfo& callee = m.functions[static_cast<size_t>(in.imm)];
                    Op op = static_cast<Op>(in.op);
                    bool needsCo = op == Op::Spawn || op == Op::AwaitCall;
                    if (needsCo != callee.IsCoroutine()) bad(at + (needsCo ? "spawn/await target is not a coroutine" : "call target is a coroutine"));
                    uint32_t base = op == Op::Call ? in.a : in.b;
                    if (base + callee.params.size() > f.numRegs) bad(at + "argument window exceeds the register file");
                    break;
                }
                default: break;
            }
            Op op = static_cast<Op>(in.op);
            if (op == Op::CallN && in.imm >= 0 && static_cast<size_t>(in.imm) < m.natives.size()) {
                // argument count is validated at bind time against the registered signature
            }
            if (op == Op::AwaitAny) {
                if (in.imm < 1 || static_cast<uint32_t>(in.b) + static_cast<uint32_t>(in.imm) > f.numRegs) bad(at + "invalid task group");
                else if (in.c < f.resumes.size() && (f.resumes[in.c].anyBase != in.b || f.resumes[in.c].anyCount != in.imm || f.resumes[in.c].wait != WaitKind::Any))
                    bad(at + "resume point does not describe the awaited task group");
            }
            if (op == Op::CancelAll) {
                if (in.b < 1 || static_cast<uint32_t>(in.a) + in.b > f.numRegs) bad(at + "invalid task group");
            }
            if (op == Op::AwaitTime || op == Op::AwaitFrames || op == Op::AwaitTask || op == Op::AwaitCall || op == Op::AwaitAny) {
                if (!f.IsCoroutine()) bad(at + "await outside a coroutine");
                else if (in.c >= f.resumes.size()) bad(at + "resume point index out of range");
                else if (f.resumes[in.c].pc != pc + 1) bad(at + "resume point does not follow its await");
            }
            if ((op == Op::Ret || op == Op::RetN) && f.ret == tid::Void && f.outSlots == 0) bad(at + "value return in a void function");
            if ((op == Op::Ret || op == Op::RetV) && f.outSlots != 0) bad(at + "a function with reference parameters must return through RetN");
            if (op == Op::IdxMul && in.imm <= 0) bad(at + "invalid array bound");
            if (op == Op::ArrOff || op == Op::ArrAdd || op == Op::ArrRemove || op == Op::ArrResize || op == Op::ArrReserve) {
                const bool flagged = op == Op::ArrAdd || op == Op::ArrResize || op == Op::ArrReserve;
                const int64_t stride = flagged ? (in.imm & detail::kArrStrideMask) : in.imm;
                if (flagged && detail::ArrElemType(in.imm) != 0 && (detail::ArrElemType(in.imm) >= ntypes || m.types.types[detail::ArrElemType(in.imm)].slots != stride)) bad(at + "invalid array element type");
                if (in.imm < 0 || stride <= 0) bad(at + "invalid array stride");
                else if (op == Op::ArrAdd && static_cast<uint64_t>(in.b) + static_cast<uint64_t>(stride) > f.numRegs) bad(at + "array element exceeds the register file");
            }
            if (op == Op::ArrAlgo) {
                const uint32_t stride = static_cast<uint32_t>(in.imm & detail::kArrStrideMask), sub = in.c & 0xFFu, kind = in.c >> 8;
                uint32_t argSlots = 0;
                bool scalarOnly = false;
                switch (sub) {
                    case detail::kAlgoInsert: argSlots = 1 + stride; break;
                    case detail::kAlgoSwapRemove: argSlots = 1; break;
                    case detail::kAlgoReverse: case detail::kAlgoSort: argSlots = 0; break;
                    case detail::kAlgoSwap: case detail::kAlgoRemoveRange: argSlots = 2; break;
                    case detail::kAlgoIndexOf: case detail::kAlgoContains: case detail::kAlgoRemove: case detail::kAlgoSum: case detail::kAlgoMin: case detail::kAlgoMax: argSlots = 1; break;
                    case detail::kAlgoAddRange: argSlots = 3; break;
                    case detail::kAlgoMapGet: case detail::kAlgoMapRemove: case detail::kAlgoMapHas: argSlots = 1; break;
                    case detail::kAlgoMapSet: case detail::kAlgoMapTryGet: argSlots = stride; break;
                    default: bad(at + "unknown array operation"); break;
                }
                scalarOnly = sub == detail::kAlgoIndexOf || sub == detail::kAlgoContains || sub == detail::kAlgoSort || sub == detail::kAlgoRemove || (sub >= detail::kAlgoSum && sub <= detail::kAlgoMax);
                if (in.imm < 0 || stride == 0) bad(at + "invalid array stride");
                else if (detail::ArrElemType(in.imm) != 0 && (detail::ArrElemType(in.imm) >= ntypes || m.types.types[detail::ArrElemType(in.imm)].slots != stride)) bad(at + "invalid array element type");
                else if (sub >= detail::kAlgoMapGet && sub <= detail::kAlgoMapTryGet && (stride < 2 || kind == detail::kKindF32 || kind == detail::kKindF64)) bad(at + "invalid map operation");
                else if (kind > detail::kKindString) bad(at + "invalid array element kind");
                else if (scalarOnly && stride != 1) bad(at + "array search and sort need single-slot elements");
                else if (static_cast<uint64_t>(in.b) + argSlots > f.numRegs) bad(at + "array operation arguments exceed the register file");
            }
            if (op == Op::VAdd || op == Op::VSub || op == Op::VMul || op == Op::VDiv) {
                if (in.imm < 2 || in.imm > 16) bad(at + "invalid lane count");
                else if (static_cast<uint64_t>(in.a) + in.imm > f.numRegs || static_cast<uint64_t>(in.b) + in.imm > f.numRegs || static_cast<uint64_t>(in.c) + in.imm > f.numRegs) bad(at + "lanes exceed the register file");
            }
            if (op == Op::VAddK || op == Op::VSubK || op == Op::VMulK || op == Op::VDivK || op == Op::MovN || op == Op::ConcatN) {
                // ConcatN joins up to kMaxConcatOperands strings (the code generator's cap); the lane operations stay at 16
                const uint32_t maxLanes = op == Op::ConcatN ? detail::kMaxConcatOperands : 16;
                if (in.c < 2 || in.c > maxLanes) bad(at + "invalid lane count");
                else if (static_cast<uint64_t>(in.a) + in.c > f.numRegs || static_cast<uint64_t>(in.b) + in.c > f.numRegs) bad(at + "lanes exceed the register file");
            }
            if (op == Op::LdGA || op == Op::StGA) {
                if (in.b == 0 || in.imm < 0) bad(at + "invalid array access");
            }
            if (op == Op::LdRA || op == Op::StRA) {
                const uint32_t count = static_cast<uint32_t>(in.imm) & 0xFFFFu, k = static_cast<uint32_t>(in.imm) >> 16;
                if (count == 0 || static_cast<uint64_t>(in.b) + k + count > f.numRegs) bad(at + "array access outside the register file");
            }
            if (op == Op::ArrLdF || op == Op::ArrStF) {
                const uint32_t stride = static_cast<uint32_t>(in.imm) >> 16, field = static_cast<uint32_t>(in.imm) & 0xFFFFu;
                if (stride == 0 || field >= stride) bad(at + "invalid array element layout");
            }
            if (op == Op::ArrLdN || op == Op::ArrStN) {
                if (in.imm <= 1) bad(at + "invalid array stride");
                else if (static_cast<uint64_t>(in.a) + static_cast<uint64_t>(in.imm) > f.numRegs) bad(at + "array element exceeds the register file");
            }
            if (op == Op::SpanIdx) {
                if (static_cast<uint64_t>(in.b) + 3 > f.numRegs) bad(at + "span exceeds the register file");
            }
            if (op == Op::SpanFill || op == Op::SpanCopy) {
                if (in.imm < 1) bad(at + "invalid element size");
                else if (static_cast<uint64_t>(in.a) + 3 > f.numRegs || static_cast<uint64_t>(in.b) + (op == Op::SpanFill ? static_cast<uint64_t>(in.imm) : 3u) > f.numRegs)
                    bad(at + "span or element exceeds the register file");
            }
            if (op == Op::SpanSlice) {
                if (static_cast<uint64_t>(in.a) + 3 > f.numRegs || static_cast<uint64_t>(in.b) + 3 > f.numRegs || static_cast<uint64_t>(in.c) + 2 > f.numRegs)
                    bad(at + "span exceeds the register file");
            }
            if (op == Op::RetN) {
                uint32_t want = f.ret == tid::Void ? 0 : (f.ret < ntypes ? m.types.types[f.ret].slots : 1);
                want += f.outSlots;
                if (in.b != want || in.b == 0 || static_cast<uint32_t>(in.a) + in.b > f.numRegs) bad(at + "invalid struct return");
            }
        }
    }
    return errors.size() == before;
}

// ---------------------------------------------------------------------------
// Disassembler
// ---------------------------------------------------------------------------
std::string DisassembleModule(const Module& m) {
    std::string out;
    char buf[256];
    out += "module '" + m.moduleId + "' scriptStateVersion=" + std::to_string(m.scriptStateVersion) + "\n";
    out += "  " + std::to_string(m.functions.size()) + " functions, " + std::to_string(m.globals.size()) + " globals, " +
           std::to_string(m.natives.size()) + " natives, " + std::to_string(m.code.size()) + " instructions\n";
    for (const auto& n : m.natives) out += std::string("  native ") + (n.async ? "async " : "") + n.signature + "\n";
    for (const auto& g : m.globals) {
        out += "  global " + g.name + " : " + m.types.Name(g.type) + " slot=" + std::to_string(g.slot);
        if (g.flags & kGlobalTransient) out += " transient";
        if (g.flags & kGlobalConst) out += " const";
        if (g.flags & kGlobalExtern) out += " extern";
        if (g.flags & kGlobalExpose) out += " expose";
        out += "\n";
    }
    for (const auto& f : m.functions) {
        out += "\nfunction " + f.stableId + "  regs=" + std::to_string(f.numRegs);
        if (f.flags & kFnCoroutine) out += " coroutine";
        if (f.flags & kFnAsync) out += " async";
        if (f.flags & kFnSafe) out += " safe";
        if (f.flags & kFnSuspend) out += " suspend";
        if (f.flags & kFnPure) out += " pure";
        out += "\n";
        for (size_t i = 0; i < f.resumes.size(); ++i) {
            const auto& r = f.resumes[i];
            out += "  resume[" + std::to_string(i) + "] '" + r.id + "' pc=" + std::to_string(r.pc) + " live={";
            for (size_t k = 0; k < r.live.size(); ++k) { if (k) out += ", "; out += r.live[k].id + "@r" + std::to_string(r.live[k].reg); }
            out += "}\n";
        }
        for (uint32_t pc = f.codeStart; pc < f.codeEnd; ++pc) {
            const Instr& in = m.code[pc];
            std::snprintf(buf, sizeof(buf), "  %5u  %-12s a=%-4u b=%-4u c=%-4u imm=%d", pc, OpName(static_cast<Op>(in.op)),
                          static_cast<unsigned>(in.a), static_cast<unsigned>(in.b), static_cast<unsigned>(in.c), in.imm);
            out += buf;
            Op op = static_cast<Op>(in.op);
            if ((op == Op::Call || op == Op::Spawn || op == Op::AwaitCall) && in.imm >= 0 && static_cast<size_t>(in.imm) < m.functions.size())
                out += "   ; " + m.functions[static_cast<size_t>(in.imm)].name;
            else if ((op == Op::CallN || op == Op::StartNative) && in.imm >= 0 && static_cast<size_t>(in.imm) < m.natives.size())
                out += "   ; " + m.natives[static_cast<size_t>(in.imm)].name;
            else if ((op == Op::LoadStr || op == Op::Trap) && in.imm >= 0 && static_cast<size_t>(in.imm) < m.strings.size())
                out += "   ; \"" + m.strings[static_cast<size_t>(in.imm)] + "\"";
            if (pc < m.dbgLine.size()) out += "   ; line " + std::to_string(m.dbgLine[pc]);
            out += "\n";
        }
    }
    return out;
}

}  // namespace rscript
