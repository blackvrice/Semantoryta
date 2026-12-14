#include <semantoryta/diagnostics/Diagnostic.hpp>

#include <array>
#include <format>

#include <semantoryta/serialization/Json.hpp>

namespace semantoryta {

std::string_view severityName(Severity s) noexcept {
    constexpr std::array<std::string_view, 5> kNames{"hint", "info", "warning", "error", "fatal"};
    const auto i = static_cast<usize>(s);
    return i < kNames.size() ? kNames[i] : std::string_view("?");
}

Diagnostic Diagnostic::fromError(const Error& e, Severity severity) {
    Diagnostic d;
    d.code = e.code;
    d.severity = severity;
    d.message = e.message;
    d.location = e.location;
    d.stack = e.stack;
    d.backend = e.backend;
    d.language = e.backend;
    return d;
}

std::string Diagnostic::toJson() const {
    std::string s = "{";
    s += std::format("\"code\":\"{}\",\"severity\":\"{}\",\"message\":\"{}\"", errorCodeName(code),
                     severityName(severity), jsonEscape(message));
    s += std::format(",\"file\":\"{}\",\"line\":{},\"column\":{},\"endLine\":{},\"endColumn\":{}",
                     jsonEscape(location.file), location.line, location.column, location.endLine, location.endColumn);
    s += std::format(",\"language\":\"{}\",\"backend\":\"{}\",\"context\":{},\"script\":{},\"instance\":{}",
                     jsonEscape(language), jsonEscape(backend), context, script, instance);
    if (!backendCode.empty()) {
        s += std::format(",\"backendCode\":\"{}\"", jsonEscape(backendCode));
    }
    if (!suggestedFix.empty()) {
        s += std::format(",\"suggestedFix\":\"{}\"", jsonEscape(suggestedFix));
    }
    s += ",\"stack\":[";
    for (usize i = 0; i < stack.size(); ++i) {
        if (i != 0) {
            s += ",";
        }
        s += std::format("{{\"function\":\"{}\",\"file\":\"{}\",\"line\":{}}}", jsonEscape(stack[i].function),
                         jsonEscape(stack[i].location.file), stack[i].location.line);
    }
    s += "]}";
    return s;
}

std::string Diagnostic::toText() const {
    std::string where;
    if (!location.file.empty()) {
        where = location.line != 0 ? std::format("{}:{}:{}: ", location.file, location.line, location.column)
                                   : std::format("{}: ", location.file);
    }
    std::string s = std::format("{}{}[{}]: {}", where, severityName(severity), errorCodeName(code), message);
    for (const StackFrame& f : stack) {
        s += std::format("\n    at {} ({}:{})", f.function.empty() ? "<chunk>" : f.function, f.location.file,
                         f.location.line);
    }
    return s;
}

std::string redactHostPaths(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    usize i = 0;
    const auto isPathChar = [](char c) {
        return c != ' ' && c != '\t' && c != '\n' && c != '"' && c != '\'' && c != ')' && c != '(' && c != ',' &&
               c != ';' && c != '<' && c != '>';
    };
    while (i < text.size()) {
        bool absolute = false;
        // C:\ · C:/
        if (i + 2 < text.size() && ((text[i] >= 'A' && text[i] <= 'Z') || (text[i] >= 'a' && text[i] <= 'z')) &&
            text[i + 1] == ':' && (text[i + 2] == '\\' || text[i + 2] == '/') &&
            (i == 0 || !isPathChar(text[i - 1]) || text[i - 1] == '[')) {
            absolute = true;
        }
        // \\server\share
        if (!absolute && i + 1 < text.size() && text[i] == '\\' && text[i + 1] == '\\') {
            absolute = true;
        }
        // POSIX 절대 경로의 흔한 뿌리
        if (!absolute && text[i] == '/' && (i == 0 || !isPathChar(text[i - 1]))) {
            for (std::string_view root : {"/home/", "/Users/", "/tmp/", "/var/", "/opt/", "/usr/", "/etc/", "/root/",
                                          "/mnt/", "/private/", "/srv/"}) {
                if (text.substr(i, root.size()) == root) {
                    absolute = true;
                    break;
                }
            }
        }
        if (!absolute) {
            out.push_back(text[i++]);
            continue;
        }
        usize end = i;
        usize lastSep = i;
        while (end < text.size() && isPathChar(text[end])) {
            if (text[end] == '/' || text[end] == '\\') {
                lastSep = end;
            }
            ++end;
        }
        out += "<host>/";
        out += text.substr(lastSep + 1, end - lastSep - 1);
        i = end;
    }
    return out;
}

Diagnostic sanitizeForUntrusted(const Diagnostic& d) {
    Diagnostic s = d;
    s.message = redactHostPaths(d.message);
    s.location.file = redactHostPaths(d.location.file);
    for (StackFrame& f : s.stack) {
        f.location.file = redactHostPaths(f.location.file);
        f.function = redactHostPaths(f.function);
    }
    s.suggestedFix = redactHostPaths(d.suggestedFix);
    if (d.code == ErrorCode::InternalError || d.code == ErrorCode::BackendError || d.code == ErrorCode::IoError) {
        s.message = std::format("{} (details are in the host log)", errorCodeName(d.code));
    }
    return s;
}

void DiagnosticSink::report(Diagnostic d) {
    Listener l;
    {
        std::scoped_lock lock(m_mutex);
        if (m_capacity == 0) {
            return;
        }
        if (m_items.size() >= m_capacity) {
            m_items.erase(m_items.begin());
        }
        m_items.push_back(d);
        l = m_listener;
    }
    if (l) {
        l(d);
    }
}

void DiagnosticSink::setListener(Listener l) {
    std::scoped_lock lock(m_mutex);
    m_listener = std::move(l);
}

std::vector<Diagnostic> DiagnosticSink::snapshot() const {
    std::scoped_lock lock(m_mutex);
    return m_items;
}

void DiagnosticSink::clear() {
    std::scoped_lock lock(m_mutex);
    m_items.clear();
}

void DiagnosticSink::setCapacity(usize n) {
    std::scoped_lock lock(m_mutex);
    m_capacity = n;
    while (m_items.size() > m_capacity) {
        m_items.erase(m_items.begin());
    }
}

} // namespace semantoryta
