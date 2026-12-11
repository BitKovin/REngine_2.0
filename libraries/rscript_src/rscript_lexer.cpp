// rscript_lexer.cpp - tokenizer with source locations and literal parsing.
#ifndef RSCRIPT_INTERNAL
#define RSCRIPT_INTERNAL
#endif
#include "../rscript.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <locale>
#include <sstream>

namespace rscript {
namespace detail {

const char* TokName(Tok t) {
    switch (t) {
        case Tok::Eof: return "end of file";
        case Tok::Ident: return "identifier";
        case Tok::IntLit: return "integer literal";
        case Tok::FloatLit: return "float literal";
        case Tok::StringLit: return "string literal";
        case Tok::Pragma: return "#pragma";
        case Tok::Hash: return "#";
        case Tok::HashHash: return "##";
        case Tok::LParen: return "(";   case Tok::RParen: return ")";
        case Tok::LBrace: return "{";   case Tok::RBrace: return "}";
        case Tok::LBracket: return "["; case Tok::RBracket: return "]";
        case Tok::Semi: return ";";     case Tok::Comma: return ",";
        case Tok::Dot: return ".";      case Tok::DotDot: return "..";  case Tok::Colon: return ":";
        case Tok::Question: return "?";
        case Tok::Plus: return "+";     case Tok::Minus: return "-";
        case Tok::Star: return "*";     case Tok::Slash: return "/";
        case Tok::Percent: return "%";  case Tok::Amp: return "&";
        case Tok::Pipe: return "|";     case Tok::Caret: return "^";
        case Tok::Tilde: return "~";    case Tok::Bang: return "!";
        case Tok::Less: return "<";     case Tok::Greater: return ">";
        case Tok::Assign: return "=";
        case Tok::PlusAssign: return "+=";   case Tok::MinusAssign: return "-=";
        case Tok::StarAssign: return "*=";   case Tok::SlashAssign: return "/=";
        case Tok::PercentAssign: return "%="; case Tok::AmpAssign: return "&=";
        case Tok::PipeAssign: return "|=";   case Tok::CaretAssign: return "^=";
        case Tok::ShlAssign: return "<<=";   case Tok::ShrAssign: return ">>=";
        case Tok::EqEq: return "==";    case Tok::NotEq: return "!=";
        case Tok::FatArrow: return "=>";
        case Tok::LessEq: return "<=";  case Tok::GreaterEq: return ">=";
        case Tok::AndAnd: return "&&";  case Tok::OrOr: return "||";
        case Tok::Shl: return "<<";     case Tok::Shr: return ">>";
        case Tok::PlusPlus: return "++"; case Tok::MinusMinus: return "--";
#define RSCRIPT_X(name, text) case Tok::Kw##name: return text;
        RSCRIPT_KEYWORDS(RSCRIPT_X)
#undef RSCRIPT_X
        case Tok::Count: break;
    }
    return "?";
}

namespace {

// A decimal literal as the lexer collects it ("12.5e-3": digits, optional '.', optional exponent, no sign) rewritten without
// its decimal point ("125e-4"), so strtod/strtof read it the same way in every C locale. The exponent saturates far beyond
// any double's range. `belowOne` tells whether the magnitude is less than 1 (true for zero too).
std::string WithoutDecimalPoint(const std::string& text, bool& belowOne) {
    const size_t e = text.find_first_of("eE");
    const std::string mant = text.substr(0, e);
    long long exp = 0;
    if (e != std::string::npos) {
        size_t k = e + 1;
        bool neg = false;
        if (k < text.size() && (text[k] == '+' || text[k] == '-')) neg = text[k++] == '-';
        for (; k < text.size(); ++k) exp = std::min(exp * 10 + (text[k] - '0'), 100000LL);
        if (neg) exp = -exp;
    }
    std::string digits = mant;
    const size_t dot = mant.find('.');
    if (dot != std::string::npos) {
        digits = mant.substr(0, dot) + mant.substr(dot + 1);
        exp -= static_cast<long long>(mant.size() - dot - 1);
    }
    const size_t first = digits.find_first_not_of('0');
    belowOne = first == std::string::npos || static_cast<long long>(digits.size() - first) - 1 + exp < 0;
    return digits + "e" + std::to_string(exp);
}

}  // namespace

bool ParseFloatLiteral(const std::string& text, double& d, float& f) {
    // istringstream with the classic locale: independent of the process locale and
    // available on every standard library (unlike floating-point std::from_chars).
    // On underflow the stream fails with MSVC's library (1e-400, or 1e-50 as a float) but yields 0 or a subnormal with
    // libstdc++. An underflow is a valid literal, so it is re-read with strtod/strtof, which round to the nearest
    // subnormal or zero.
    bool belowOne = false;
    {
        std::istringstream ss(text);
        ss.imbue(std::locale::classic());
        ss >> d;
        if (ss.fail()) {
            const std::string plain = WithoutDecimalPoint(text, belowOne);
            if (!belowOne) return false;
            d = std::strtod(plain.c_str(), nullptr);
        }
    }
    {
        std::istringstream ss(text);
        ss.imbue(std::locale::classic());
        ss >> f;
        if (ss.fail()) {
            const std::string plain = WithoutDecimalPoint(text, belowOne);
            // Otherwise the text already parsed as a double, so this is a float overflow: the literal is valid as a double
            // only. Mark it with infinity; semantic analysis rejects it where a 'float' is required.
            f = belowOne ? std::strtof(plain.c_str(), nullptr) : std::numeric_limits<float>::infinity();
        }
    }
    return true;
}

namespace {

const std::unordered_map<std::string, Tok>& Keywords() {
    static const std::unordered_map<std::string, Tok> table = [] {
        std::unordered_map<std::string, Tok> t;
#define RSCRIPT_X(name, text) t.emplace(text, Tok::Kw##name);
        RSCRIPT_KEYWORDS(RSCRIPT_X)
#undef RSCRIPT_X
        return t;
    }();
    return table;
}

bool IsIdentStart(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
bool IsDigit(char c) { return c >= '0' && c <= '9'; }
bool IsIdentChar(char c) { return IsIdentStart(c) || IsDigit(c); }
int HexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

void AppendUtf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) out.push_back(static_cast<char>(cp));
    else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

class Lexer {
public:
    Lexer(uint32_t sourceId, const std::string& text, DiagSink& sink, std::vector<Token>& out)
        : src_(sourceId), t_(text), sink_(sink), out_(out) {}

    void Run() {
        if (t_.size() >= 3 && static_cast<unsigned char>(t_[0]) == 0xEF && static_cast<unsigned char>(t_[1]) == 0xBB &&
            static_cast<unsigned char>(t_[2]) == 0xBF) {
            i_ = 3;   // skip UTF-8 byte order mark
            col_ = 1;
        }
        bool bol = true, space = false;
        while (true) {
            // whitespace and comments
            while (i_ < t_.size()) {
                char c = t_[i_];
                if (c == '\n') { Advance(); bol = true; space = true; lineTokens_ = 0; }
                else if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') { Advance(); space = true; }
                else if (c == '/' && i_ + 1 < t_.size() && t_[i_ + 1] == '/') {
                    while (i_ < t_.size() && t_[i_] != '\n') Advance();
                    space = true;
                } else if (c == '/' && i_ + 1 < t_.size() && t_[i_ + 1] == '*') {
                    SourceLoc start = Here();
                    Advance(); Advance();
                    bool closed = false;
                    while (i_ < t_.size()) {
                        if (t_[i_] == '*' && i_ + 1 < t_.size() && t_[i_ + 1] == '/') { Advance(); Advance(); closed = true; break; }
                        if (t_[i_] == '\n') { bol = true; lineTokens_ = 0; }
                        Advance();
                    }
                    if (!closed) sink_.Error(DiagCode::UnterminatedComment, start, "unterminated block comment");
                    space = true;
                } else break;
            }
            if (i_ >= t_.size()) break;
            size_t before = out_.size();
            LexToken(bol, space);
            if (out_.size() != before) { ++lineTokens_; bol = false; space = false; }
            else { space = true; }   // diagnosed invalid character: skipped
        }
        Token eof;
        eof.kind = Tok::Eof;
        eof.loc = Here();
        eof.bol = true;
        out_.push_back(std::move(eof));
    }

private:
    uint32_t src_;
    const std::string& t_;
    DiagSink& sink_;
    std::vector<Token>& out_;
    size_t i_ = 0;
    uint32_t line_ = 1, col_ = 1;
    uint32_t lineTokens_ = 0;

    SourceLoc Here() const {
        SourceLoc l;
        l.source = src_; l.line = line_; l.col = col_; l.offset = static_cast<uint32_t>(i_);
        return l;
    }
    void Advance() {
        if (i_ >= t_.size()) return;
        if (t_[i_] == '\n') { ++line_; col_ = 1; } else ++col_;
        ++i_;
    }
    char Peek(size_t k = 0) const { return i_ + k < t_.size() ? t_[i_ + k] : '\0'; }

    void Emit(Tok kind, const SourceLoc& loc, bool bol, bool space, size_t startIdx) {
        Token tk;
        tk.kind = kind;
        tk.loc = loc;
        tk.bol = bol;
        tk.space = space;
        tk.length = static_cast<uint32_t>(i_ - startIdx);
        out_.push_back(std::move(tk));
    }

    bool InIncludeDirective() const {
        size_t n = out_.size();
        return lineTokens_ == 2 && n >= 2 && out_[n - 2].kind == Tok::Hash && out_[n - 1].kind == Tok::Ident &&
               out_[n - 1].text == "include";
    }

    void LexToken(bool bol, bool space) {
        SourceLoc loc = Here();
        size_t start = i_;
        char c = Peek();
        if (IsIdentStart(c)) {
            while (IsIdentChar(Peek())) Advance();
            std::string word = t_.substr(start, i_ - start);
            auto it = Keywords().find(word);
            Emit(it != Keywords().end() ? it->second : Tok::Ident, loc, bol, space, start);
            out_.back().text = std::move(word);
            return;
        }
        if (IsDigit(c) || (c == '.' && IsDigit(Peek(1)))) { LexNumber(loc, bol, space); return; }
        if (c == '$' && Peek(1) == '"') { LexInterpolated(loc, bol, space); return; }
        if (c == '"') { LexString(loc, bol, space); return; }
        if (c == '<' && InIncludeDirective()) {
            Advance();
            size_t b = i_;
            while (i_ < t_.size() && t_[i_] != '>' && t_[i_] != '\n') Advance();
            if (Peek() != '>') {
                sink_.Error(DiagCode::InvalidDirective, loc, "unterminated <...> in #include");
                return;
            }
            std::string name = t_.substr(b, i_ - b);
            Advance();
            Emit(Tok::StringLit, loc, bol, space, start);
            out_.back().text = name;
            out_.back().litFlags = kLitAngled;
            return;
        }
        // operators and punctuation (longest match)
        auto two = [&](char a, char b) { return Peek() == a && Peek(1) == b; };
        auto op = [&](Tok k, int len) {
            for (int n = 0; n < len; ++n) Advance();
            Emit(k, loc, bol, space, start);
        };
        switch (c) {
            case '(': op(Tok::LParen, 1); return;
            case ')': op(Tok::RParen, 1); return;
            case '{': op(Tok::LBrace, 1); return;
            case '}': op(Tok::RBrace, 1); return;
            case '[': op(Tok::LBracket, 1); return;
            case ']': op(Tok::RBracket, 1); return;
            case ';': op(Tok::Semi, 1); return;
            case ',': op(Tok::Comma, 1); return;
            case '.': if (two('.', '.')) op(Tok::DotDot, 2); else op(Tok::Dot, 1); return;
            case ':': op(Tok::Colon, 1); return;
            case '?': op(Tok::Question, 1); return;
            case '~': op(Tok::Tilde, 1); return;
            case '#': if (two('#', '#')) op(Tok::HashHash, 2); else op(Tok::Hash, 1); return;
            case '+': if (two('+', '+')) op(Tok::PlusPlus, 2); else if (two('+', '=')) op(Tok::PlusAssign, 2); else op(Tok::Plus, 1); return;
            case '-': if (two('-', '-')) op(Tok::MinusMinus, 2); else if (two('-', '=')) op(Tok::MinusAssign, 2); else op(Tok::Minus, 1); return;
            case '*': if (two('*', '=')) op(Tok::StarAssign, 2); else op(Tok::Star, 1); return;
            case '/': if (two('/', '=')) op(Tok::SlashAssign, 2); else op(Tok::Slash, 1); return;
            case '%': if (two('%', '=')) op(Tok::PercentAssign, 2); else op(Tok::Percent, 1); return;
            case '^': if (two('^', '=')) op(Tok::CaretAssign, 2); else op(Tok::Caret, 1); return;
            case '!': if (two('!', '=')) op(Tok::NotEq, 2); else op(Tok::Bang, 1); return;
            case '=': if (two('=', '=')) op(Tok::EqEq, 2); else if (two('=', '>')) op(Tok::FatArrow, 2); else op(Tok::Assign, 1); return;
            case '&': if (two('&', '&')) op(Tok::AndAnd, 2); else if (two('&', '=')) op(Tok::AmpAssign, 2); else op(Tok::Amp, 1); return;
            case '|': if (two('|', '|')) op(Tok::OrOr, 2); else if (two('|', '=')) op(Tok::PipeAssign, 2); else op(Tok::Pipe, 1); return;
            case '<':
                if (Peek(1) == '<' && Peek(2) == '=') op(Tok::ShlAssign, 3);
                else if (two('<', '<')) op(Tok::Shl, 2);
                else if (two('<', '=')) op(Tok::LessEq, 2);
                else op(Tok::Less, 1);
                return;
            case '>':
                if (Peek(1) == '>' && Peek(2) == '=') op(Tok::ShrAssign, 3);
                else if (two('>', '>')) op(Tok::Shr, 2);
                else if (two('>', '=')) op(Tok::GreaterEq, 2);
                else op(Tok::Greater, 1);
                return;
            default: break;
        }
        char buf[64];
        unsigned char uc = static_cast<unsigned char>(c);
        if (uc >= 0x20 && uc < 0x7F) std::snprintf(buf, sizeof(buf), "invalid character '%c'", c);
        else std::snprintf(buf, sizeof(buf), "invalid character (byte 0x%02X)", static_cast<unsigned>(uc));
        sink_.Error(DiagCode::InvalidCharacter, loc, buf);
        Advance();
    }

    // Decodes one escape sequence; `i_` is at the backslash. Returns false when the line or file ends right after it.
    bool DecodeEscape(std::string& value) {
        SourceLoc eloc = Here();
        Advance();
        char e = Peek();
        if (i_ >= t_.size() || e == '\n') return false;
        Advance();
        switch (e) {
            case 'n': value.push_back('\n'); break;
            case 'r': value.push_back('\r'); break;
            case 't': value.push_back('\t'); break;
            case '0': value.push_back('\0'); break;
            case '\\': value.push_back('\\'); break;
            case '"': value.push_back('"'); break;
            case '\'': value.push_back('\''); break;
            case 'x': {
                int h1 = HexVal(Peek()), h2 = h1 >= 0 ? HexVal(Peek(1)) : -1;
                if (h1 < 0 || h2 < 0) { sink_.Error(DiagCode::InvalidEscape, eloc, "\\x requires two hex digits"); break; }
                Advance(); Advance();
                value.push_back(static_cast<char>(h1 * 16 + h2));
                break;
            }
            case 'u': {
                uint32_t cp = 0;
                int n = 0;
                while (n < 4 && HexVal(Peek()) >= 0) { cp = cp * 16 + static_cast<uint32_t>(HexVal(Peek())); Advance(); ++n; }
                if (n != 4) { sink_.Error(DiagCode::InvalidEscape, eloc, "\\u requires four hex digits"); break; }
                if (cp >= 0xD800 && cp <= 0xDFFF) { sink_.Error(DiagCode::InvalidEscape, eloc, "\\u escape names a surrogate"); break; }
                AppendUtf8(value, cp);
                break;
            }
            default:
                sink_.Error(DiagCode::InvalidEscape, eloc, std::string("unknown escape sequence '\\") + e + "'");
                break;
        }
        return true;
    }

    void EmitSynth(Tok kind, const SourceLoc& loc, bool bol, bool space, const char* text = nullptr) {
        Token tk;
        tk.kind = kind;
        tk.loc = loc;
        tk.bol = bol;
        tk.space = space;
        tk.length = 1;
        if (text) tk.text = text;
        out_.push_back(std::move(tk));
    }

    // `$"text {expr} more"` (DesignAdditions AW) is desugared here into ordinary tokens:
    //   ( "text " + $str(expr) + " more" )
    // `$str` is a compiler-internal pseudo function that the checker resolves by the type of its argument. `{{` and `}}` are literal braces.
    // The hole is lexed in place (nested braces, strings and nested interpolations included), so every token keeps its real location.
    void LexInterpolated(const SourceLoc& loc, bool bol, bool space) {
        Advance(); Advance();   // $ and opening quote
        EmitSynth(Tok::LParen, loc, bol, space);
        std::string lit;
        bool any = false, closed = false, bad = false;
        auto flush = [&](const SourceLoc& at) {
            if (lit.empty()) return;
            if (!IsValidUtf8(lit)) sink_.Error(DiagCode::InvalidUtf8, at, "string literal is not valid UTF-8");
            if (any) EmitSynth(Tok::Plus, at, false, true);
            EmitSynth(Tok::StringLit, at, false, true);
            out_.back().text = std::move(lit);
            lit.clear();
            any = true;
        };
        while (i_ < t_.size() && !bad) {
            const char c = Peek();
            if (c == '"') { Advance(); closed = true; break; }
            if (c == '\n') break;
            if (c == '\\') { if (!DecodeEscape(lit)) break; continue; }
            if (c == '{' && Peek(1) == '{') { lit.push_back('{'); Advance(); Advance(); continue; }
            if (c == '}' && Peek(1) == '}') { lit.push_back('}'); Advance(); Advance(); continue; }
            if (c == '}') {
                sink_.Error(DiagCode::InvalidCharacter, Here(), "a single '}' in an interpolated string; write '}}' for a literal brace");
                Advance();
                continue;
            }
            if (c != '{') { lit.push_back(c); Advance(); continue; }
            // a hole
            const SourceLoc hole = Here();
            Advance();
            flush(loc);
            if (any) EmitSynth(Tok::Plus, hole, false, true);
            EmitSynth(Tok::Ident, hole, false, true, "$str");
            EmitSynth(Tok::LParen, hole, false, false);
            any = true;
            int depth = 0;
            size_t tokens = 0;
            bool holeClosed = false;
            while (true) {
                while (i_ < t_.size() && (t_[i_] == ' ' || t_[i_] == '\t' || t_[i_] == '\r')) Advance();
                if (i_ >= t_.size() || t_[i_] == '\n') break;
                const char h = t_[i_];
                if (h == '}' && depth == 0) { holeClosed = true; break; }
                if (h == '{') ++depth;
                else if (h == '}') --depth;
                const size_t before = out_.size();
                LexToken(false, true);
                tokens += out_.size() - before;
            }
            if (!holeClosed) {
                sink_.Error(DiagCode::UnterminatedString, hole, "unterminated '{' in an interpolated string");
                bad = true;
                break;
            }
            if (tokens == 0) sink_.Error(DiagCode::InvalidCharacter, hole, "an interpolation hole needs an expression: '{expression}'");
            EmitSynth(Tok::RParen, Here(), false, false);
            Advance();   // the closing brace
        }
        if (!bad) {
            if (!closed) sink_.Error(DiagCode::UnterminatedString, loc, "unterminated string literal");
            flush(loc);
            if (!any) { EmitSynth(Tok::StringLit, loc, false, true); }   // `$""` and `$"{{}}"`-free empty text
        }
        EmitSynth(Tok::RParen, loc, false, false);
    }

    void LexString(const SourceLoc& loc, bool bol, bool space) {
        size_t start = i_;
        Advance();   // opening quote
        std::string value;
        bool closed = false;
        while (i_ < t_.size()) {
            char c = Peek();
            if (c == '"') { Advance(); closed = true; break; }
            if (c == '\n') break;
            if (c == '\\') {
                if (!DecodeEscape(value)) break;
                continue;
            }
            value.push_back(c);
            Advance();
        }
        if (!closed) {
            sink_.Error(DiagCode::UnterminatedString, loc, "unterminated string literal");
        } else if (!IsValidUtf8(value)) {
            sink_.Error(DiagCode::InvalidUtf8, loc, "string literal is not valid UTF-8");
        }
        Emit(Tok::StringLit, loc, bol, space, start);
        out_.back().text = std::move(value);
    }

    void LexNumber(const SourceLoc& loc, bool bol, bool space) {
        size_t start = i_;
        int base = 10;
        bool isFloat = false;
        std::string digits;
        uint8_t flags = 0;
        if (Peek() == '0' && (Peek(1) == 'x' || Peek(1) == 'X')) base = 16;
        else if (Peek() == '0' && (Peek(1) == 'b' || Peek(1) == 'B')) base = 2;
        else if (Peek() == '0' && (Peek(1) == 'o' || Peek(1) == 'O')) base = 8;
        if (base != 10) {
            Advance(); Advance();
            flags |= kLitNonDecimal;
            while (HexVal(Peek()) >= 0 || Peek() == '_') {
                // For base 16 'u'/'l' suffix letters are not hex digits, so this is unambiguous.
                if (Peek() != '_') digits.push_back(Peek());
                Advance();
            }
            if (digits.empty()) { sink_.Error(DiagCode::InvalidNumber, loc, "missing digits after base prefix"); Finish(loc, bol, space, start, true, 0, 0, 0, flags); return; }
        } else {
            while (IsDigit(Peek()) || Peek() == '_') { if (Peek() != '_') digits.push_back(Peek()); Advance(); }
            if (Peek() == '.' && IsDigit(Peek(1))) {
                isFloat = true;
                digits.push_back('.');
                Advance();
                while (IsDigit(Peek()) || Peek() == '_') { if (Peek() != '_') digits.push_back(Peek()); Advance(); }
            } else if (digits.empty() && Peek() == '.') {
                // ".5" handled above by the caller check
            }
            if ((Peek() == 'e' || Peek() == 'E') &&
                (IsDigit(Peek(1)) || ((Peek(1) == '+' || Peek(1) == '-') && IsDigit(Peek(2))))) {
                isFloat = true;
                digits.push_back('e');
                Advance();
                if (Peek() == '+' || Peek() == '-') { digits.push_back(Peek()); Advance(); }
                while (IsDigit(Peek())) { digits.push_back(Peek()); Advance(); }
            }
        }
        // suffixes
        if (isFloat) {
            if (Peek() == 'f' || Peek() == 'F') { flags |= kLitF32; Advance(); }
            else if (Peek() == 'd' || Peek() == 'D') { flags |= kLitF64; Advance(); }
        } else {
            for (int k = 0; k < 2; ++k) {
                if ((Peek() == 'u' || Peek() == 'U') && !(flags & kLitUnsigned)) { flags |= kLitUnsigned; Advance(); }
                else if ((Peek() == 'l' || Peek() == 'L') && !(flags & kLitLong)) { flags |= kLitLong; Advance(); }
            }
        }
        if (IsIdentChar(Peek())) {
            sink_.Error(DiagCode::InvalidNumber, loc, "invalid suffix on numeric literal");
            while (IsIdentChar(Peek())) Advance();
            Finish(loc, bol, space, start, true, 0, 0, 0, flags);
            return;
        }
        if (isFloat) {
            double d = 0;
            float f = 0;
            if (!ParseFloatLiteral(digits, d, f)) {
                sink_.Error(DiagCode::LiteralOverflow, loc, "floating-point literal is out of range");
                d = 0; f = 0;
            }
            Finish(loc, bol, space, start, false, 0, d, f, flags, true);
            return;
        }
        if (base == 10 && digits.size() > 1 && digits[0] == '0') {
            sink_.Error(DiagCode::AmbiguousOctal, loc, "leading zero is ambiguous; use 0o for octal or remove the zero");
            Finish(loc, bol, space, start, true, 0, 0, 0, flags);
            return;
        }
        uint64_t v = 0;
        bool overflow = false;
        for (char ch : digits) {
            uint64_t dv = static_cast<uint64_t>(HexVal(ch));
            if (dv >= static_cast<uint64_t>(base)) {
                sink_.Error(DiagCode::InvalidNumber, loc, std::string("digit '") + ch + "' is not valid in this base");
                overflow = false;
                Finish(loc, bol, space, start, true, 0, 0, 0, flags);
                return;
            }
            if (v > (std::numeric_limits<uint64_t>::max() - dv) / static_cast<uint64_t>(base)) { overflow = true; break; }
            v = v * static_cast<uint64_t>(base) + dv;
        }
        if (overflow) {
            sink_.Error(DiagCode::LiteralOverflow, loc, "integer literal does not fit in 64 bits");
            v = 0;
        }
        Finish(loc, bol, space, start, false, v, 0, 0, flags);
    }

    void Finish(const SourceLoc& loc, bool bol, bool space, size_t start, bool bad, uint64_t iv, double dv, float fv,
                uint8_t flags, bool isFloat = false) {
        (void)bad;
        Emit(isFloat ? Tok::FloatLit : Tok::IntLit, loc, bol, space, start);
        Token& tk = out_.back();
        tk.ival = iv;
        tk.fval = dv;
        tk.f32val = fv;
        tk.litFlags = flags;
        tk.text = t_.substr(start, i_ - start);
    }
};

}  // namespace

void Lex(uint32_t sourceId, const std::string& text, DiagSink& sink, std::vector<Token>& out) {
    Lexer lx(sourceId, text, sink, out);
    lx.Run();
}

}  // namespace detail
}  // namespace rscript
