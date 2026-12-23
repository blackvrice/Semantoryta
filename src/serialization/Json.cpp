#include <semantoryta/serialization/Json.hpp>

#include <charconv>
#include <cmath>
#include <format>

#include <axiontela/text/Utf8.hpp>

#if !defined(__cpp_lib_to_chars)
// Apple libc++ 에는 부동소수 from_chars 가 없다 → C 로케일에 묶은 strtod_l (Lexer.cpp 와 같은 방식)
#include <cstdlib>
#include <locale.h>
#include <string>
#if defined(__APPLE__)
#include <xlocale.h>
#endif
#endif

namespace semantoryta {

namespace {
// 엄격한 UTF-8 검사 (Axiontela 의 디코더가 잘못된 바이트를 U+FFFD 로 바꾼다 — 원문이 U+FFFD 가 아니면 잘못된 입력)
bool validUtf8(std::string_view s) noexcept {
    usize i = 0;
    while (i < s.size()) {
        const usize start = i;
        const char32_t cp = axiontela::utf8::decodeNext(s, i);
        if (cp == axiontela::utf8::kReplacement && s.substr(start, 3) != "\xEF\xBF\xBD") {
            return false;
        }
    }
    return true;
}

bool parseF64(const char* first, const char* last, f64& out) {
#if defined(__cpp_lib_to_chars)
    const auto [p, ec] = std::from_chars(first, last, out);
    return ec == std::errc() && p == last;
#else
    static const locale_t cLocale = newlocale(LC_ALL_MASK, "C", locale_t{});
    const std::string text(first, last);
    char* end = nullptr;
    out = strtod_l(text.c_str(), &end, cLocale);
    return end == text.c_str() + text.size();
#endif
}
} // namespace

bool isValidUtf8(std::string_view s) noexcept {
    return validUtf8(s);
}

std::string jsonEscape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (const char ch : s) {
        const auto c = static_cast<unsigned char>(ch);
        switch (ch) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        case '\b':
            out += "\\b";
            break;
        case '\f':
            out += "\\f";
            break;
        default:
            if (c < 0x20) {
                out += std::format("\\u{:04x}", static_cast<unsigned>(c));
            } else {
                out.push_back(ch);
            }
        }
    }
    return out;
}

namespace {

Result<> write(const Value& v, std::string& out, const JsonWriteOptions& o, u32 depth) {
    if (depth > 256) {
        return makeError(ErrorCode::LimitExceeded, "JSON nesting too deep");
    }
    const auto newline = [&](u32 d) {
        if (o.pretty) {
            out.push_back('\n');
            out.append(static_cast<usize>(d) * o.indent, ' ');
        }
    };
    switch (v.type()) {
    case ValueType::Null:
        out += "null";
        return {};
    case ValueType::Bool:
        out += *v.get_if<bool>() ? "true" : "false";
        return {};
    case ValueType::Float32:
    case ValueType::Float64: {
        const f64 d = *v.toDouble();
        if (!std::isfinite(d)) {
            return makeError(ErrorCode::TypeError, "JSON cannot represent NaN or infinity");
        }
        if (v.type() == ValueType::Float32) {
            out += std::format("{}", *v.get_if<f32>());
        } else {
            out += std::format("{}", d);
        }
        return {};
    }
    case ValueType::String:
        out.push_back('"');
        out += jsonEscape(*v.string());
        out.push_back('"');
        return {};
    case ValueType::Array: {
        out.push_back('[');
        bool first = true;
        for (const Value& item : *v.arrayItems()) {
            if (!first) {
                out.push_back(',');
            }
            first = false;
            newline(depth + 1);
            if (auto r = write(item, out, o, depth + 1); !r) {
                return r;
            }
        }
        if (!first) {
            newline(depth);
        }
        out.push_back(']');
        return {};
    }
    case ValueType::Map: {
        out.push_back('{');
        bool first = true;
        for (const MapEntry& e : *v.mapEntries()) {
            if (!e.key.isString()) {
                return makeError(ErrorCode::TypeError, std::format("JSON object key must be String, got {}",
                                                                   e.key.typeName()));
            }
            if (!first) {
                out.push_back(',');
            }
            first = false;
            newline(depth + 1);
            out.push_back('"');
            out += jsonEscape(*e.key.string());
            out += o.pretty ? "\": " : "\":";
            if (auto r = write(e.value, out, o, depth + 1); !r) {
                return r;
            }
        }
        if (!first) {
            newline(depth);
        }
        out.push_back('}');
        return {};
    }
    default:
        if (v.isInteger()) {
            out += v.toDisplayString();
            return {};
        }
        return makeError(ErrorCode::TypeError, std::format("JSON cannot represent {}", v.typeName()));
    }
}

class Parser {
public:
    Parser(std::string_view s, const JsonReadOptions& o) : m_s(s), m_o(o) {}

    Result<Value> parseDocument() {
        skipWs();
        auto v = parseValue(0);
        if (!v) {
            return v;
        }
        skipWs();
        if (m_pos != m_s.size()) {
            return fail("trailing characters after JSON value");
        }
        return v;
    }

private:
    std::unexpected<Error> fail(std::string_view what) const {
        u32 line = 1;
        u32 col = 1;
        for (usize i = 0; i < m_pos && i < m_s.size(); ++i) {
            if (m_s[i] == '\n') {
                ++line;
                col = 1;
            } else {
                ++col;
            }
        }
        return makeError(ErrorCode::SyntaxError, std::format("JSON: {}", what), SourceLocation{"", line, col, 0, 0});
    }
    void skipWs() {
        while (m_pos < m_s.size() &&
               (m_s[m_pos] == ' ' || m_s[m_pos] == '\t' || m_s[m_pos] == '\n' || m_s[m_pos] == '\r')) {
            ++m_pos;
        }
    }
    bool consume(std::string_view lit) {
        if (m_s.substr(m_pos, lit.size()) == lit) {
            m_pos += lit.size();
            return true;
        }
        return false;
    }

    Result<Value> parseValue(u32 depth) {
        if (depth > m_o.maxDepth) {
            return fail("nesting too deep");
        }
        if (m_pos >= m_s.size()) {
            return fail("unexpected end of input");
        }
        const char c = m_s[m_pos];
        if (c == '{') {
            return parseObject(depth);
        }
        if (c == '[') {
            return parseArray(depth);
        }
        if (c == '"') {
            auto s = parseString();
            if (!s) {
                return std::unexpected(s.error());
            }
            return Value(std::move(*s));
        }
        if (consume("true")) {
            return Value(true);
        }
        if (consume("false")) {
            return Value(false);
        }
        if (consume("null")) {
            return Value();
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            return parseNumber();
        }
        return fail(std::format("unexpected character '{}'", c));
    }

    Result<Value> parseNumber() {
        const usize start = m_pos;
        bool isFloat = false;
        if (m_s[m_pos] == '-') {
            ++m_pos;
        }
        if (m_pos >= m_s.size()) {
            return fail("bad number");
        }
        if (m_s[m_pos] == '0') {
            ++m_pos;
        } else if (m_s[m_pos] >= '1' && m_s[m_pos] <= '9') {
            while (m_pos < m_s.size() && m_s[m_pos] >= '0' && m_s[m_pos] <= '9') {
                ++m_pos;
            }
        } else {
            return fail("bad number");
        }
        if (m_pos < m_s.size() && m_s[m_pos] == '.') {
            isFloat = true;
            ++m_pos;
            const usize digits = m_pos;
            while (m_pos < m_s.size() && m_s[m_pos] >= '0' && m_s[m_pos] <= '9') {
                ++m_pos;
            }
            if (m_pos == digits) {
                return fail("bad number (no digits after '.')");
            }
        }
        if (m_pos < m_s.size() && (m_s[m_pos] == 'e' || m_s[m_pos] == 'E')) {
            isFloat = true;
            ++m_pos;
            if (m_pos < m_s.size() && (m_s[m_pos] == '+' || m_s[m_pos] == '-')) {
                ++m_pos;
            }
            const usize digits = m_pos;
            while (m_pos < m_s.size() && m_s[m_pos] >= '0' && m_s[m_pos] <= '9') {
                ++m_pos;
            }
            if (m_pos == digits) {
                return fail("bad number (no exponent digits)");
            }
        }
        const char* b = m_s.data() + start;
        const char* e = m_s.data() + m_pos;
        if (!isFloat) {
            i64 i = 0;
            auto [p, ec] = std::from_chars(b, e, i);
            if (ec == std::errc() && p == e) {
                return Value(i);
            }
        }
        f64 d = 0;
        if (!parseF64(b, e, d) || !std::isfinite(d)) {
            return fail("number out of range");
        }
        return Value(d);
    }

    Result<std::string> parseString() {
        ++m_pos; // "
        std::string out;
        while (true) {
            if (m_pos >= m_s.size()) {
                return fail("unterminated string");
            }
            const char c = m_s[m_pos++];
            if (c == '"') {
                break;
            }
            if (static_cast<unsigned char>(c) < 0x20) {
                return fail("control character in string");
            }
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (m_pos >= m_s.size()) {
                return fail("bad escape");
            }
            const char esc = m_s[m_pos++];
            switch (esc) {
            case '"':
                out.push_back('"');
                break;
            case '\\':
                out.push_back('\\');
                break;
            case '/':
                out.push_back('/');
                break;
            case 'b':
                out.push_back('\b');
                break;
            case 'f':
                out.push_back('\f');
                break;
            case 'n':
                out.push_back('\n');
                break;
            case 'r':
                out.push_back('\r');
                break;
            case 't':
                out.push_back('\t');
                break;
            case 'u': {
                auto cp = hex4();
                if (!cp) {
                    return std::unexpected(cp.error());
                }
                char32_t code = *cp;
                if (code >= 0xD800 && code <= 0xDBFF) {
                    if (!consume("\\u")) {
                        return fail("unpaired surrogate");
                    }
                    auto lo = hex4();
                    if (!lo || *lo < 0xDC00 || *lo > 0xDFFF) {
                        return fail("bad surrogate pair");
                    }
                    code = 0x10000 + ((code - 0xD800) << 10) + (*lo - 0xDC00);
                } else if (code >= 0xDC00 && code <= 0xDFFF) {
                    return fail("unpaired surrogate");
                }
                axiontela::utf8::append(out, code);
                break;
            }
            default:
                return fail("bad escape");
            }
        }
        if (!validUtf8(out)) {
            return fail("invalid UTF-8 in string");
        }
        return out;
    }

    Result<char32_t> hex4() {
        if (m_pos + 4 > m_s.size()) {
            return fail("bad \\u escape");
        }
        char32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = m_s[m_pos++];
            v <<= 4;
            if (c >= '0' && c <= '9') {
                v |= static_cast<char32_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                v |= static_cast<char32_t>(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                v |= static_cast<char32_t>(c - 'A' + 10);
            } else {
                return fail("bad \\u escape");
            }
        }
        return v;
    }

    Result<Value> parseArray(u32 depth) {
        ++m_pos;
        Value::Array items;
        skipWs();
        if (consume("]")) {
            return Value::array(std::move(items));
        }
        while (true) {
            skipWs();
            auto v = parseValue(depth + 1);
            if (!v) {
                return v;
            }
            items.push_back(std::move(*v));
            skipWs();
            if (consume("]")) {
                return Value::array(std::move(items));
            }
            if (!consume(",")) {
                return fail("expected ',' or ']'");
            }
        }
    }

    Result<Value> parseObject(u32 depth) {
        ++m_pos;
        Value::Map entries;
        skipWs();
        if (consume("}")) {
            return Value::map(std::move(entries));
        }
        while (true) {
            skipWs();
            if (m_pos >= m_s.size() || m_s[m_pos] != '"') {
                return fail("expected object key");
            }
            auto key = parseString();
            if (!key) {
                return std::unexpected(key.error());
            }
            for (const MapEntry& e : entries) {
                if (*e.key.string() == *key) {
                    return fail(std::format("duplicate key '{}'", *key));
                }
            }
            skipWs();
            if (!consume(":")) {
                return fail("expected ':'");
            }
            skipWs();
            auto v = parseValue(depth + 1);
            if (!v) {
                return v;
            }
            entries.push_back(MapEntry{Value(std::move(*key)), std::move(*v)});
            skipWs();
            if (consume("}")) {
                return Value::map(std::move(entries));
            }
            if (!consume(",")) {
                return fail("expected ',' or '}'");
            }
        }
    }

    std::string_view m_s;
    const JsonReadOptions& m_o;
    usize m_pos = 0;
};

} // namespace

Result<std::string> toJson(const Value& v, const JsonWriteOptions& options) {
    std::string out;
    if (auto r = write(v, out, options, 0); !r) {
        return std::unexpected(r.error());
    }
    return out;
}

Result<Value> parseJson(std::string_view text, const JsonReadOptions& options) {
    if (text.size() > options.maxBytes) {
        return makeError(ErrorCode::LimitExceeded, "JSON input too large");
    }
    return Parser(text, options).parseDocument();
}

} // namespace semantoryta
