// rscript_stdlib_string.cpp - string members (`s.Length`, `s.Contains(x)`, `s.Substring(i, n)`, `s[i]` ...) and the Parse natives.
//
// Strings are immutable sequences of BYTES: UTF-8 is stored and compared as is, never interpreted, so Length, indexes and
// Substring positions are byte offsets and ToUpper / ToLower / Trim only know ASCII. Everything here is deterministic and
// platform independent (no locale, no printf). Member syntax is resolved by the checker: `s.Name(args)` calls the native
// registered as "string.Name" with `s` as the first argument. Functions that only read are pure (usable in `pure` code and on
// worker threads, like `==` on strings); functions that build a new string allocate in the instance's string pool and, like
// ToString, run on the owner thread.
#include "../rscript.h"

#include <charconv>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rscript {
namespace {

using SView = std::string_view;

bool BadRange(NativeCall& c, const char* what, int64_t start, int64_t count, size_t len) {
    c.Fail(std::string(what) + ": range [" + std::to_string(start) + ", " + std::to_string(start) + " + " + std::to_string(count) +
           ") is out of range (length " + std::to_string(len) + ")", FaultKind::IndexOutOfRange);
    return false;
}

// ---- readers (pure) ------------------------------------------------------------------------------------------------
uint32_t S_Length(SView s) { return static_cast<uint32_t>(s.size()); }
// Compare(a, b): -1, 0 or 1 by byte-wise lexicographic order (unsigned bytes; a proper prefix is smaller). The order of `<` on strings and of Sort.
int32_t S_Compare(SView a, SView b) { const int c = a.compare(b); return c < 0 ? -1 : (c > 0 ? 1 : 0); }
bool S_Contains(SView s, SView x) { return s.find(x) != SView::npos; }
bool S_StartsWith(SView s, SView x) { return s.size() >= x.size() && s.compare(0, x.size(), x) == 0; }
bool S_EndsWith(SView s, SView x) { return s.size() >= x.size() && s.compare(s.size() - x.size(), x.size(), x) == 0; }
int32_t S_IndexOf(SView s, SView x) { size_t p = s.find(x); return p == SView::npos ? -1 : static_cast<int32_t>(p); }
int32_t S_LastIndexOf(SView s, SView x) { size_t p = s.rfind(x); return p == SView::npos ? -1 : static_cast<int32_t>(p); }
// IndexOf(x, start): the search begins at byte `start` (0 ..= Length; Length only finds an empty x).
int32_t S_IndexOfFrom(NativeCall& c, SView s, SView x, int64_t start) {
    if (start < 0 || static_cast<uint64_t>(start) > s.size()) { BadRange(c, "IndexOf", start, 0, s.size()); return -1; }
    size_t p = s.find(x, static_cast<size_t>(start));
    return p == SView::npos ? -1 : static_cast<int32_t>(p);
}
// s[i]: the byte at index i
uint8_t S_At(NativeCall& c, SView s, int64_t i) {
    if (i < 0 || static_cast<uint64_t>(i) >= s.size()) {
        c.Fail("string index " + std::to_string(i) + " is out of range (length " + std::to_string(s.size()) + ")", FaultKind::IndexOutOfRange);
        return 0;
    }
    return static_cast<uint8_t>(s[static_cast<size_t>(i)]);
}

// ---- builders (allocate a script string) -----------------------------------------------------------------------------
std::string S_Substring2(NativeCall& c, SView s, int64_t start, int64_t count) {
    if (start < 0 || count < 0 || static_cast<uint64_t>(start) > s.size() || static_cast<uint64_t>(count) > s.size() - static_cast<uint64_t>(start)) {
        BadRange(c, "Substring", start, count, s.size());
        return std::string();
    }
    return std::string(s.substr(static_cast<size_t>(start), static_cast<size_t>(count)));
}
std::string S_Substring1(NativeCall& c, SView s, int64_t start) {
    if (start < 0 || static_cast<uint64_t>(start) > s.size()) { BadRange(c, "Substring", start, 0, s.size()); return std::string(); }
    return std::string(s.substr(static_cast<size_t>(start)));
}
std::string S_ToUpper(SView s) { std::string r(s); for (char& ch : r) if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A'); return r; }
std::string S_ToLower(SView s) { std::string r(s); for (char& ch : r) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a'); return r; }
bool IsSpace(char ch) { return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\v' || ch == '\f'; }
std::string S_TrimStart(SView s) { size_t b = 0; while (b < s.size() && IsSpace(s[b])) ++b; return std::string(s.substr(b)); }
std::string S_TrimEnd(SView s) { size_t e = s.size(); while (e > 0 && IsSpace(s[e - 1])) --e; return std::string(s.substr(0, e)); }
std::string S_Trim(SView s) {
    size_t b = 0, e = s.size();
    while (b < e && IsSpace(s[b])) ++b;
    while (e > b && IsSpace(s[e - 1])) --e;
    return std::string(s.substr(b, e - b));
}
// Replaces every non-overlapping occurrence, scanning left to right. The result size is checked BEFORE it is built, so a
// replacement that would explode a string faults instead of exhausting host memory.
std::string S_Replace(NativeCall& c, SView s, SView from, SView to) {
    if (from.empty()) { c.Fail("Replace: the text to replace is empty"); return std::string(); }
    int64_t count = 0;
    for (size_t p = s.find(from); p != SView::npos; p = s.find(from, p + from.size())) ++count;
    if (count == 0) return std::string(s);
    const int64_t total = static_cast<int64_t>(s.size()) + count * (static_cast<int64_t>(to.size()) - static_cast<int64_t>(from.size()));
    if (total > static_cast<int64_t>(c.MaxStringBytes())) { c.Fail("string exceeds the maximum string size", FaultKind::OutOfMemory); return std::string(); }
    std::string r;
    r.reserve(static_cast<size_t>(total));
    size_t last = 0;
    for (size_t p = s.find(from); p != SView::npos; p = s.find(from, last)) {
        r.append(s.substr(last, p - last));
        r.append(to);
        last = p + from.size();
    }
    r.append(s.substr(last));
    return r;
}

// Split(sep): every field, empty ones included ("a,,b" -> {"a", "", "b"}; "" -> {""}); an empty separator is an error.
std::vector<std::string> S_Split(NativeCall& c, SView s, SView sep) {
    std::vector<std::string> out;
    if (sep.empty()) { c.Fail("Split: the separator is empty"); return out; }
    size_t last = 0;
    for (size_t p = s.find(sep); p != SView::npos; p = s.find(sep, last)) {
        out.emplace_back(s.substr(last, p - last));
        last = p + sep.size();
    }
    out.emplace_back(s.substr(last));
    return out;
}
// Lines(): split at '\n', a '\r' before it is dropped; a trailing newline does not add an empty last line; the empty string has no lines.
std::vector<std::string> S_Lines(SView s) {
    std::vector<std::string> out;
    size_t last = 0;
    while (last < s.size()) {
        const size_t nl = s.find('\n', last);
        const size_t stop = nl == SView::npos ? s.size() : nl;
        size_t end = stop;
        if (end > last && s[end - 1] == '\r') --end;
        out.emplace_back(s.substr(last, end - last));
        if (nl == SView::npos) break;
        last = nl + 1;
    }
    return out;
}
// Join(parts, sep): the exact result size is checked against the string limit before anything is built.
std::string S_Join(NativeCall& c, std::vector<std::string> parts, SView sep) {
    uint64_t total = 0;
    for (const std::string& p : parts) total += p.size();
    if (!parts.empty()) total += static_cast<uint64_t>(sep.size()) * (parts.size() - 1);
    if (total > c.MaxStringBytes()) { c.Fail("string exceeds the maximum string size", FaultKind::OutOfMemory); return std::string(); }
    std::string r;
    r.reserve(static_cast<size_t>(total));
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i) r.append(sep);
        r.append(parts[i]);
    }
    return r;
}

// ---- Parse*: the whole text must be the number (no spaces, no '+', no hex); out of range or malformed is None ----------
template <class T> std::optional<T> ParseInt(SView s) {
    if (s.empty()) return std::nullopt;
    T v{};
    auto r = std::from_chars(s.data(), s.data() + s.size(), v);
    if (r.ec != std::errc() || r.ptr != s.data() + s.size()) return std::nullopt;
    return v;
}
template <class T> std::optional<T> ParseReal(SView s) {
    if (s.empty()) return std::nullopt;
    T v{};
    auto r = std::from_chars(s.data(), s.data() + s.size(), v);
    if (r.ec != std::errc() || r.ptr != s.data() + s.size() || !std::isfinite(v)) return std::nullopt;   // "inf" / "nan" are not numbers here
    return v;
}
std::optional<int32_t> P_I32(SView s) { return ParseInt<int32_t>(s); }
std::optional<int64_t> P_I64(SView s) { return ParseInt<int64_t>(s); }
std::optional<uint32_t> P_U32(SView s) { return ParseInt<uint32_t>(s); }
std::optional<uint64_t> P_U64(SView s) { return ParseInt<uint64_t>(s); }
std::optional<float> P_F32(SView s) { return ParseReal<float>(s); }
std::optional<double> P_F64(SView s) { return ParseReal<double>(s); }
std::optional<bool> P_Bool(SView s) {
    if (s == "true") return true;
    if (s == "false") return false;
    return std::nullopt;
}

}  // namespace

void Engine::RegisterStringNatives() {
    const NativeInfo pure = NativeInfo::Pure();
    NativeInfo alloc;   // like ToString: deterministic and effect-free, but it allocates a script string (owner thread only)
    alloc.domain = ThreadDomain::Owner;
    alloc.effects = kFxAlloc;
    alloc.deterministic = true;

    RegisterFunction("string.Length", &S_Length, pure);
    RegisterFunction("string.Compare", &S_Compare, pure);
    RegisterFunction("string.Contains", &S_Contains, pure);
    RegisterFunction("string.StartsWith", &S_StartsWith, pure);
    RegisterFunction("string.EndsWith", &S_EndsWith, pure);
    RegisterFunction("string.IndexOf", &S_IndexOf, pure);
    RegisterFunction("string.IndexOf", &S_IndexOfFrom, pure);
    RegisterFunction("string.LastIndexOf", &S_LastIndexOf, pure);
    RegisterFunction("string.At", &S_At, pure);
    RegisterFunction("string.Substring", &S_Substring2, alloc);
    RegisterFunction("string.Substring", &S_Substring1, alloc);
    RegisterFunction("string.ToUpper", &S_ToUpper, alloc);
    RegisterFunction("string.ToLower", &S_ToLower, alloc);
    RegisterFunction("string.Trim", &S_Trim, alloc);
    RegisterFunction("string.TrimStart", &S_TrimStart, alloc);
    RegisterFunction("string.TrimEnd", &S_TrimEnd, alloc);
    RegisterFunction("string.Replace", &S_Replace, alloc);
    RegisterFunction("string.Split", &S_Split, alloc);
    RegisterFunction("string.Lines", &S_Lines, alloc);
    RegisterFunction("Join", &S_Join, alloc);

    RegisterFunction("ParseInt32", &P_I32, pure);
    RegisterFunction("ParseInt64", &P_I64, pure);
    RegisterFunction("ParseUInt32", &P_U32, pure);
    RegisterFunction("ParseUInt64", &P_U64, pure);
    RegisterFunction("ParseFloat", &P_F32, pure);
    RegisterFunction("ParseDouble", &P_F64, pure);
    RegisterFunction("ParseBool", &P_Bool, pure);
}

}  // namespace rscript
