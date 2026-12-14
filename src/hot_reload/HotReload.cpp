#include <semantoryta/hot_reload/HotReload.hpp>

#include <algorithm>
#include <format>
#include <fstream>
#include <sstream>

#include <axiontela/utility/Sha256.hpp>

namespace semantoryta {

namespace {

std::optional<std::string> readAll(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) {
        return std::nullopt;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    return std::move(ss).str();
}

std::string digestOf(std::string_view text) {
    return axiontela::toHex(axiontela::sha256(text));
}

} // namespace

HotReloader::HotReloader(Runtime& runtime) : m_runtime(runtime) {}

Result<> HotReloader::watch(Context& context, ScriptId script, std::filesystem::path file) {
    const ScriptSource* src = context.source(script);
    if (src == nullptr) {
        return makeError(ErrorCode::InvalidHandle, std::format("unknown script id {}", script));
    }
    if (file.empty()) {
        file = src->hostPath;
    }
    if (file.empty()) {
        return makeError(ErrorCode::InvalidArgument,
                         std::format("script '{}' has no file to watch (loaded from memory)", src->name));
    }
    std::error_code ec;
    Watched w;
    w.context = context.id();
    w.script = script;
    w.file = file;
    w.stamp = std::filesystem::last_write_time(file, ec);
    if (ec) {
        return makeError(ErrorCode::NotFound, std::format("cannot watch '{}'", file.filename().string()));
    }
    w.digest = digestOf(src->code);
    unwatch(w.context, script);
    m_watched.push_back(std::move(w));
    return {};
}

void HotReloader::unwatch(ContextId context, ScriptId script) {
    std::erase_if(m_watched, [&](const Watched& w) { return w.context == context && w.script == script; });
}

void HotReloader::unwatchContext(ContextId context) {
    std::erase_if(m_watched, [&](const Watched& w) { return w.context == context; });
}

void HotReloader::notify(const ReloadEvent& e) {
    if (m_listener) {
        m_listener(e);
    }
    Value::Map payload{MapEntry{Value("context"), Value(e.context)}, MapEntry{Value("script"), Value(e.script)},
                       MapEntry{Value("success"), Value(e.success)},
                       MapEntry{Value("instances"), Value(e.instancesMigrated)},
                       MapEntry{Value("milliseconds"), Value(e.milliseconds)}};
    if (e.error) {
        payload.push_back(MapEntry{Value("error"), Value(e.error->message)});
    }
    (void)m_runtime.publish("semantoryta.reload", Value::map(std::move(payload)), /*deferred=*/true);
}

ReloadEvent HotReloader::reload(Context& context, ScriptId script, std::string newCode, const ReloadOptions& options) {
    ReloadEvent e;
    e.context = context.id();
    e.oldScript = script;
    const ScriptSource* old = context.source(script);
    if (old == nullptr) {
        e.error = Error{ErrorCode::InvalidHandle, std::format("unknown script id {}", script), {}, {}, {}};
        notify(e);
        return e;
    }
    e.script = old->name;
    ScriptSource next = *old;
    next.code = std::move(newCode);
    const auto start = std::chrono::steady_clock::now();
    auto r = context.reload(script, next, options);
    e.milliseconds = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - start).count();
    if (r) {
        e.success = true;
        e.newScript = r->newScript;
        e.instancesMigrated = r->instancesMigrated;
        for (Watched& w : m_watched) {
            if (w.context == e.context && w.script == script) {
                w.script = r->newScript;
                w.digest = digestOf(next.code);
            }
        }
    } else {
        e.error = r.error();
    }
    notify(e);
    return e;
}

std::vector<ReloadEvent> HotReloader::poll(const ReloadOptions& options) {
    std::vector<ReloadEvent> events;
    // reload 가 m_watched 를 고치므로 사본을 돈다
    const std::vector<Watched> snapshot = m_watched;
    for (const Watched& w : snapshot) {
        std::error_code ec;
        const auto stamp = std::filesystem::last_write_time(w.file, ec);
        if (ec || stamp == w.stamp) {
            continue;
        }
        auto text = readAll(w.file);
        for (Watched& live : m_watched) {
            if (live.context == w.context && live.script == w.script) {
                live.stamp = stamp;
            }
        }
        if (!text) {
            continue; // 저장 중 (편집기가 파일을 바꾸는 중) — 다음 poll 에
        }
        if (digestOf(*text) == w.digest) {
            continue; // 내용이 같다
        }
        Context* ctx = m_runtime.context(w.context);
        if (ctx == nullptr) {
            unwatchContext(w.context);
            continue;
        }
        events.push_back(reload(*ctx, w.script, std::move(*text), options));
    }
    return events;
}

} // namespace semantoryta
