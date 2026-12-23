// 호스트 쪽 Worker 클라이언트: 프레임 읽기 스레드 + 요청 · 응답 · 호스트 호출 중계 + 시간 초과 강제 종료.
#include <semantoryta/isolation/Isolation.hpp>

#include <chrono>
#include <condition_variable>
#include <deque>
#include <format>
#include <mutex>
#include <thread>

#include "ProcessHandle.hpp"

namespace semantoryta::isolation {

struct WorkerProcess::Impl {
    std::unique_ptr<detail::ProcessHandle> proc;
    std::mutex mutex;
    std::condition_variable cv;
    std::deque<u8> buffer;
    bool eof = false;
    std::thread reader; // std::jthread 는 Apple libc++ 에 없다 — terminate() 가 합류한다
    u64 bytesReceived = 0;

    void startReader() {
        reader = std::thread([this] {
            u8 chunk[16384];
            for (;;) {
                const i64 n = proc->readSome(chunk, sizeof(chunk));
                std::lock_guard lock(mutex);
                if (n <= 0) {
                    eof = true;
                    cv.notify_all();
                    return;
                }
                buffer.insert(buffer.end(), chunk, chunk + n);
                bytesReceived += static_cast<u64>(n);
                cv.notify_all();
            }
        });
    }

    // 0 = 성공, 1 = EOF, 2 = 시간 초과
    int readExact(u8* out, usize size, std::chrono::steady_clock::time_point deadline) {
        std::unique_lock lock(mutex);
        usize got = 0;
        while (got < size) {
            if (!buffer.empty()) {
                const usize take = std::min(size - got, buffer.size());
                std::copy_n(buffer.begin(), take, out + got);
                buffer.erase(buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(take));
                got += take;
                continue;
            }
            if (eof) {
                return 1;
            }
            if (cv.wait_until(lock, deadline) == std::cv_status::timeout && buffer.empty() && !eof) {
                return 2;
            }
        }
        return 0;
    }
};

WorkerProcess::WorkerProcess() : m_impl(std::make_unique<Impl>()) {}

WorkerProcess::~WorkerProcess() {
    terminate();
}

void WorkerProcess::terminate() noexcept {
    if (m_impl && m_impl->proc) {
        m_impl->proc->kill();
        if (m_impl->reader.joinable()) {
            m_impl->reader.join();
        }
    }
}

bool WorkerProcess::alive() const noexcept {
    return m_impl && m_impl->proc && m_impl->proc->alive();
}

int WorkerProcess::exitCode() const noexcept {
    return m_impl && m_impl->proc ? m_impl->proc->exitCode() : -1;
}

Result<std::unique_ptr<WorkerProcess>> WorkerProcess::spawn(const WorkerConfig& config, HostCallFn hostCall, PrintFn print) {
    if (config.executable.empty()) {
        return makeError(ErrorCode::InvalidArgument, "WorkerConfig::executable is empty");
    }
    auto proc = detail::launchWorker(config.executable, config.process);
    if (!proc) {
        return std::unexpected(proc.error());
    }
    std::unique_ptr<WorkerProcess> w(new WorkerProcess());
    w->m_impl->proc = std::move(*proc);
    w->m_impl->startReader();
    w->m_hostCall = std::move(hostCall);
    w->m_print = std::move(print);
    w->m_requestTimeoutMs = config.process.requestTimeoutMs;

    Value::Array perms;
    for (const std::string& p : config.permissions.allowRules()) {
        perms.push_back(Value(p));
    }
    Value::Array denies;
    for (const std::string& p : config.permissions.denyRules()) {
        denies.push_back(Value(p));
    }
    Value::Array fns;
    for (const std::string& f : config.hostFunctions) {
        fns.push_back(Value(f));
    }
    const ResourceLimits& l = config.scriptLimits;
    Value limits = Value::map({{Value("instructions"), Value(l.instructions)},
                               {Value("memoryBytes"), Value(l.memoryBytes)},
                               {Value("stackDepth"), Value(l.stackDepth)},
                               {Value("wallTimeMs"), Value(l.wallTimeMs)}});
    Value hello = Value::map({{Value("op"), Value("hello")},
                              {Value("version"), Value(kProtocolVersion)},
                              {Value("backend"), Value(config.backend)},
                              {Value("name"), Value(config.name)},
                              {Value("permissions"), Value::array(std::move(perms))},
                              {Value("deny"), Value::array(std::move(denies))},
                              {Value("hostFunctions"), Value::array(std::move(fns))},
                              {Value("limits"), std::move(limits)},
                              {Value("deterministic"), Value(config.deterministic)},
                              {Value("seed"), Value(config.seed)}});
    auto r = w->request(std::move(hello), config.process.startupTimeoutMs);
    if (!r) {
        Error e = r.error();
        e.message = "worker failed to start: " + e.message;
        return std::unexpected(std::move(e));
    }
    w->m_info = std::move(*r);
    return w;
}

Result<Value> WorkerProcess::request(Value message, u64 timeoutMs) {
    if (!alive()) {
        return makeError(ErrorCode::WorkerCrashed, std::format("worker process is not running (exit code {})", exitCode()));
    }
    const u64 id = m_nextRequest++;
    (void)message.set(Value("id"), Value(id));
    auto frame = encodeFrame(message);
    if (!frame) {
        return std::unexpected(frame.error());
    }
    ++m_stats.requests;
    m_stats.bytesSent += frame->size();
    if (!m_impl->proc->write(frame->data(), frame->size())) {
        terminate();
        return makeError(ErrorCode::WorkerCrashed, "worker process closed its input");
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs == 0 ? 3600000 : timeoutMs);
    auto timedOut = [&]() -> Result<Value> {
        ++m_stats.timeouts;
        terminate(); // 응답하지 않는 Worker 는 강제 종료 (장애 격리)
        return makeError(ErrorCode::ExecutionTimeout,
                         std::format("worker did not answer within {} ms and was terminated", timeoutMs));
    };
    for (;;) {
        int status = 0;
        auto msg = readFrame([&](u8* data, usize size) {
            status = m_impl->readExact(data, size, deadline);
            return status == 0;
        });
        m_stats.bytesReceived = m_impl->bytesReceived;
        if (status == 2) {
            return timedOut();
        }
        if (!msg) {
            terminate();
            Error e = msg.error();
            if (e.code == ErrorCode::WorkerCrashed) {
                e.message = std::format("worker process exited unexpectedly (exit code {})", exitCode());
            } else {
                e.message = "worker sent a malformed message: " + e.message; // 프로토콜 위반 = 종료
            }
            return std::unexpected(std::move(e));
        }
        const Value* op = msg->get("op");
        const std::string* opName = op != nullptr ? op->string() : nullptr;
        if (opName != nullptr && *opName == "print") {
            if (const Value* t = msg->get("text"); t != nullptr && t->string() != nullptr && m_print) {
                m_print(*t->string());
            }
            continue;
        }
        if (opName != nullptr && *opName == "hostcall") {
            ++m_stats.hostCalls;
            const Value* name = msg->get("name");
            const Value* args = msg->get("args");
            Result<Value> r = makeError(ErrorCode::PermissionDenied, "host calls are not enabled for this worker");
            if (name == nullptr || name->string() == nullptr || args == nullptr || args->arrayItems() == nullptr) {
                r = makeError(ErrorCode::InvalidArgument, "malformed host call");
            } else if (m_hostCall) {
                try {
                    r = m_hostCall(*name->string(), *args->arrayItems());
                } catch (...) {
                    r = makeError(ErrorCode::InternalError, "host call threw");
                }
            }
            Value reply = r ? Value::map({{Value("op"), Value("hostresult")}, {Value("ok"), Value(true)}, {Value("result"), *r}})
                            : Value::map({{Value("op"), Value("hostresult")},
                                          {Value("ok"), Value(false)},
                                          {Value("error"), errorToValue(r.error())}});
            auto f = encodeFrame(reply);
            if (!f) {
                f = encodeFrame(Value::map({{Value("op"), Value("hostresult")},
                                            {Value("ok"), Value(false)},
                                            {Value("error"), errorToValue(f.error())}}));
            }
            if (!f || !m_impl->proc->write(f->data(), f->size())) {
                terminate();
                return makeError(ErrorCode::WorkerCrashed, "worker process closed its input");
            }
            m_stats.bytesSent += f->size();
            continue;
        }
        const Value* rid = msg->get("id");
        if (rid == nullptr || rid->toUInt64().value_or(0) != id) {
            terminate();
            return makeError(ErrorCode::IntegrityError, "worker answered out of order (protocol violation)");
        }
        const Value* ok = msg->get("ok");
        if (ok != nullptr && ok->toBool().value_or(false)) {
            const Value* res = msg->get("result");
            return res != nullptr ? *res : Value();
        }
        const Value* err = msg->get("error");
        return std::unexpected(err != nullptr ? errorFromValue(*err) : Error{ErrorCode::BackendError, "worker error", {}, {}, {}});
    }
}

Result<ScriptId> WorkerProcess::load(std::string_view name, std::string_view code) {
    auto r = request(Value::map({{Value("op"), Value("load")}, {Value("name"), Value(std::string(name))},
                                 {Value("code"), Value(std::string(code))}}),
                     m_requestTimeoutMs);
    if (!r) {
        return std::unexpected(r.error());
    }
    auto id = r->toUInt64();
    if (!id) {
        return makeError(ErrorCode::IntegrityError, "worker returned a bad script id");
    }
    return static_cast<ScriptId>(*id);
}

Result<Value> WorkerProcess::execute(ScriptId script) {
    return request(Value::map({{Value("op"), Value("execute")}, {Value("script"), Value(script)}}), m_requestTimeoutMs);
}

Result<Value> WorkerProcess::run(std::string_view name, std::string_view code) {
    auto id = load(name, code);
    if (!id) {
        return std::unexpected(id.error());
    }
    return execute(*id);
}

Result<Value> WorkerProcess::call(std::string_view function, std::span<const Value> args) {
    return request(Value::map({{Value("op"), Value("call")}, {Value("function"), Value(std::string(function))},
                               {Value("args"), Value::array(Value::Array(args.begin(), args.end()))}}),
                   m_requestTimeoutMs);
}

Result<Value> WorkerProcess::ping() {
    return request(Value::map({{Value("op"), Value("ping")}}), m_requestTimeoutMs);
}

} // namespace semantoryta::isolation
