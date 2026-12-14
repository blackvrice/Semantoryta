// semantoryta-worker: 격리 Worker 프로세스 (docs/SECURITY.md 4장).
//
// 호스트 (semantoryta::isolation::WorkerProcess) 가 OS 제한을 걸어 실행한다. 표준 입출력의 길이 접두 SMV1 프레임만
// 주고받는다. 안에서도 스크립트는 Restricted 컨텍스트로 돈다 (이중 방어). 호스트 함수는 hello 의 hostFunctions 만
// 등록되고, 부르면 IPC 로 호스트에 넘어가 호스트가 권한을 다시 검사한다.
//
// 프로토콜 위반 (모르는 op · 순서 어김 · 깨진 프레임) 이면 바로 종료한다.

#include <cstdio>
#include <format>
#include <string>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#endif

#include <semantoryta/backend/BuiltinBackends.hpp>
#include <semantoryta/core/BuildInfo.hpp>
#include <semantoryta/isolation/Isolation.hpp>
#include <semantoryta/runtime/Runtime.hpp>

using namespace semantoryta;
using namespace semantoryta::isolation;

namespace {

bool readExact(u8* data, usize size) {
    usize got = 0;
    while (got < size) {
        const usize n = std::fread(data + got, 1, size - got, stdin);
        if (n == 0) {
            return false;
        }
        got += n;
    }
    return true;
}

bool writeAll(const u8* data, usize size) {
    if (std::fwrite(data, 1, size, stdout) != size) {
        return false;
    }
    return std::fflush(stdout) == 0;
}

void send(const Value& v) {
    if (!writeFrame(writeAll, v)) {
        std::exit(3);
    }
}

Value okReply(const Value& id, Value result) {
    return Value::map({{Value("id"), id}, {Value("ok"), Value(true)}, {Value("result"), std::move(result)}});
}

Value errReply(const Value& id, const Error& e) {
    return Value::map({{Value("id"), id}, {Value("ok"), Value(false)}, {Value("error"), errorToValue(e)}});
}

const std::string* str(const Value& m, const char* key) {
    const Value* v = m.get(key);
    return v != nullptr ? v->string() : nullptr;
}

// 호스트 함수 호출 — 응답 (hostresult) 을 기다린다
Result<Value> hostCall(const std::string& qualified, std::span<const Value> args) {
    send(Value::map({{Value("op"), Value("hostcall")},
                     {Value("name"), Value(qualified)},
                     {Value("args"), Value::array(Value::Array(args.begin(), args.end()))}}));
    auto reply = readFrame(readExact);
    if (!reply) {
        std::exit(4);
    }
    const std::string* op = str(*reply, "op");
    if (op == nullptr || *op != "hostresult") {
        std::exit(5); // 프로토콜 위반
    }
    const Value* ok = reply->get("ok");
    if (ok != nullptr && ok->toBool().value_or(false)) {
        const Value* r = reply->get("result");
        return r != nullptr ? *r : Value();
    }
    const Value* err = reply->get("error");
    return std::unexpected(err != nullptr ? errorFromValue(*err) : Error{ErrorCode::BackendError, "host call failed", {}, {}, {}});
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2 || std::string_view(argv[1]) != "--worker") {
        std::fprintf(stderr, "semantoryta-worker %s: started by semantoryta::isolation::WorkerProcess, not by hand\n",
                     std::string(buildInfo().version).c_str());
        return 2;
    }
#if defined(_WIN32)
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif

    auto hello = readFrame(readExact);
    if (!hello) {
        return 3;
    }
    const Value helloId = hello->get("id") != nullptr ? *hello->get("id") : Value();
    const std::string* op = str(*hello, "op");
    if (op == nullptr || *op != "hello" || hello->get("version") == nullptr ||
        hello->get("version")->toUInt64().value_or(0) != kProtocolVersion) {
        send(errReply(helloId, Error{ErrorCode::VersionMismatch, "expected hello with protocol version 1", {}, {}, {}}));
        return 3;
    }

    RuntimeConfig rc;
    rc.name = "semantoryta-worker";
    rc.printToLog = false;
    rc.printHandler = [](const Context&, std::string_view text) {
        send(Value::map({{Value("op"), Value("print")}, {Value("text"), Value(std::string(text))}}));
    };
    Runtime runtime(rc);
    registerBuiltinBackends(runtime);

    const std::string* backendName = str(*hello, "backend");
    const std::string* name = str(*hello, "name");
    ContextConfig cfg = ContextConfig::restricted(name != nullptr ? *name : "isolated", backendName != nullptr ? *backendName : "lua");
    if (const Value* l = hello->get("limits")) {
        auto num = [&](const char* k, u64 fallback) {
            const Value* v = l->get(k);
            return v != nullptr ? v->toUInt64().value_or(fallback) : fallback;
        };
        cfg.limits.instructions = num("instructions", cfg.limits.instructions);
        cfg.limits.memoryBytes = num("memoryBytes", cfg.limits.memoryBytes);
        cfg.limits.stackDepth = static_cast<u32>(num("stackDepth", cfg.limits.stackDepth));
        cfg.limits.wallTimeMs = num("wallTimeMs", cfg.limits.wallTimeMs);
    }
    if (const Value* ps = hello->get("permissions"); ps != nullptr && ps->arrayItems() != nullptr) {
        for (const Value& p : *ps->arrayItems()) {
            if (p.string() != nullptr) {
                (void)cfg.permissions.allow(*p.string());
            }
        }
    }
    if (const Value* ds = hello->get("deny"); ds != nullptr && ds->arrayItems() != nullptr) {
        for (const Value& p : *ds->arrayItems()) {
            if (p.string() != nullptr) {
                (void)cfg.permissions.deny(*p.string());
            }
        }
    }
    if (const Value* d = hello->get("deterministic")) {
        cfg.deterministic = d->toBool().value_or(false);
    }
    if (const Value* s = hello->get("seed")) {
        cfg.seed = s->toUInt64().value_or(0);
    }
    // 호스트 함수: 모듈별로 등록, 컨텍스트 허락 목록에 그 모듈만
    if (const Value* fs = hello->get("hostFunctions"); fs != nullptr && fs->arrayItems() != nullptr) {
        for (const Value& f : *fs->arrayItems()) {
            const std::string* q = f.string();
            if (q == nullptr) {
                continue;
            }
            const auto dot = q->rfind('.');
            if (dot == std::string::npos || dot == 0 || dot + 1 == q->size()) {
                send(errReply(helloId, Error{ErrorCode::InvalidArgument,
                                              std::format("host function '{}' must be 'module.function'", *q), {}, {}, {}}));
                return 3;
            }
            const std::string module = q->substr(0, dot);
            const std::string fname = q->substr(dot + 1);
            FunctionInfo info;
            info.name = fname;
            info.qualified = *q;
            info.variadic = true;
            info.returnType = "Any";
            info.doc = "host function (forwarded over IPC)";
            runtime.registerModule(module).rawFunction(
                fname, [qualified = *q](CallContext&, std::span<const Value> args) { return hostCall(qualified, args); },
                std::move(info));
            if (std::find(cfg.modules.nativeAllowlist.begin(), cfg.modules.nativeAllowlist.end(), module) ==
                cfg.modules.nativeAllowlist.end()) {
                cfg.modules.nativeAllowlist.push_back(module);
            }
        }
    }
    auto ctx = runtime.createContext(std::move(cfg));
    if (!ctx) {
        send(errReply(helloId, ctx.error()));
        return 3;
    }
    Context& context = **ctx;
    const IScriptBackend* backend = runtime.backend(context.config().backend);
    send(okReply(helloId, Value::map({{Value("sdk"), Value(std::string(buildInfo().version))},
                                      {Value("protocol"), Value(kProtocolVersion)},
                                      {Value("backend"), Value(backend->info().name)},
                                      {Value("language"), Value(backend->info().language)},
                                      {Value("platform"), Value(isolationSupport().platform)}})));

    for (;;) {
        auto msg = readFrame(readExact);
        if (!msg) {
            return 0; // 호스트가 닫았다
        }
        const Value id = msg->get("id") != nullptr ? *msg->get("id") : Value();
        const std::string* o = str(*msg, "op");
        if (o == nullptr) {
            return 5;
        }
        if (*o == "ping") {
            send(okReply(id, Value("pong")));
        } else if (*o == "load") {
            const std::string* n = str(*msg, "name");
            const std::string* code = str(*msg, "code");
            if (n == nullptr || code == nullptr) {
                return 5;
            }
            auto r = context.load(ScriptSource::text(*n, *code));
            send(r ? okReply(id, Value(*r)) : errReply(id, r.error()));
        } else if (*o == "execute") {
            const Value* s = msg->get("script");
            auto r = context.execute(s != nullptr ? s->toUInt64().value_or(0) : 0);
            send(r ? okReply(id, std::move(*r)) : errReply(id, r.error()));
        } else if (*o == "call") {
            const std::string* fn = str(*msg, "function");
            const Value* args = msg->get("args");
            if (fn == nullptr || args == nullptr || args->arrayItems() == nullptr) {
                return 5;
            }
            auto r = context.call(*fn, *args->arrayItems());
            send(r ? okReply(id, std::move(*r)) : errReply(id, r.error()));
        } else {
            return 5; // 모르는 op = 프로토콜 위반
        }
    }
}
