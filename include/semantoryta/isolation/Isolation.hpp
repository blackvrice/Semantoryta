#pragma once
// 격리 실행 (Isolation 모듈 — Semantoryta::Isolation). docs/SECURITY.md 4장 "Isolated Execution".
//
// 신뢰되지 않은 외부 코드 · 사용자 제작 콘텐츠는 별도 Worker 프로세스 (semantoryta-worker) 에서 돈다:
//   - 호스트 ↔ Worker 는 표준 입출력 파이프의 길이 접두 프레임 (SMV1 값) 만 주고받는다 (제한된 IPC).
//   - Worker 안에서도 스크립트는 Restricted 컨텍스트 (명령 · 메모리 · 시간 · 깊이 한도, 제한 표준 라이브러리) 로 돈다.
//   - 호스트 함수는 hostFunctions 로 허락한 이름만 IPC 로 부를 수 있고, 호스트 쪽 콜백 (hostCall) 이 권한을 다시 검사한다.
//   - 요청 시간 초과 · 비정상 종료 시 프로세스를 강제 종료한다 (장애 격리 — 호스트는 계속 돈다).
//
// 운영체제 제한 (WorkerProcess::spawn 이 건다 — 실제 보장 범위는 isolationSupport() · docs/SECURITY.md):
//   Windows: Job Object (프로세스 메모리 · CPU 시간 · 자식 프로세스 금지 · UI 제한 · 핸들 닫히면 강제 종료), 제한 토큰
//            (모든 특권 제거) + 낮은 무결성 수준 (사용자 파일 쓰기 차단), 상속 핸들 목록 제한, 최소 환경 변수.
//            ⚠ 네트워크는 OS 수준에서 막지 않는다 (AppContainer 미구현) — Worker 가 네트워크 API 를 노출하지 않을 뿐.
//   Linux/macOS: setrlimit (주소 공간 · CPU · 파일 크기 0 · 열린 파일 수 · 코어 0), 빈 환경, 다른 fd 닫기,
//            Linux 는 PR_SET_NO_NEW_PRIVS · 부모 종료 시 SIGKILL. ⚠ 파일 시스템 읽기 · 네트워크는 OS 수준에서 막지 않는다
//            (seccomp · namespace · sandbox-exec 미구현). [플랫폼 검증 안 됨 — Windows x64 에서만 시험됨]
//
// 필요한 제한을 줄 수 없는 플랫폼에서는 requireIsolation 이 거부한다 — 애플리케이션은 그때 신뢰되지 않은 스크립트를
// 실행하지 않아야 한다.

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include <semantoryta/core/Error.hpp>
#include <semantoryta/permission/Permission.hpp>
#include <semantoryta/resource/ResourceLimits.hpp>
#include <semantoryta/value/Value.hpp>

namespace semantoryta::isolation {

inline constexpr u32 kProtocolVersion = 1;
inline constexpr usize kMaxFrameBytes = usize{16} << 20;

// --- 프레임 (u32 LE 길이 + SMV1 값) ---
using ReadExactFn = std::function<bool(u8* data, usize size)>;   // 정확히 size 바이트 (실패 = EOF · 오류)
using WriteAllFn = std::function<bool(const u8* data, usize size)>;
[[nodiscard]] Result<std::vector<u8>> encodeFrame(const Value& message);
[[nodiscard]] Result<Value> readFrame(const ReadExactFn& read);
[[nodiscard]] Result<> writeFrame(const WriteAllFn& write, const Value& message);
// 오류 ↔ 값
[[nodiscard]] Value errorToValue(const Error& e);
[[nodiscard]] Error errorFromValue(const Value& v);

// --- 플랫폼 지원 ---
struct IsolationSupport {
    bool processIsolation = false;      // 별도 프로세스 + 강제 종료
    bool memoryLimit = false;           // 프로세스 메모리 상한
    bool cpuTimeLimit = false;          // 프로세스 CPU 시간 상한
    bool noChildProcesses = false;      // Worker 가 프로세스를 만들 수 없다
    bool filesystemWriteRestriction = false;
    bool filesystemReadRestriction = false;
    bool networkRestriction = false;
    bool privilegeDrop = false;         // 특권 제거 · 낮은 무결성 · no_new_privs
    std::string platform;
    std::string notes;
};
[[nodiscard]] IsolationSupport isolationSupport();

struct IsolationRequirements {
    bool memoryLimit = true;
    bool cpuTimeLimit = true;
    bool noChildProcesses = false;
    bool filesystemWriteRestriction = false;
    bool networkRestriction = false;
};
// 이 플랫폼이 요구를 만족하지 못하면 IsolationUnavailable (무엇이 빠졌는지 메시지에)
[[nodiscard]] Result<> requireIsolation(const IsolationRequirements& req);

// --- Worker 프로세스 ---
struct WorkerProcessLimits {
    u64 memoryBytes = u64{256} << 20; // 0 = 없음
    u64 cpuTimeMs = 0;                // 프로세스 전체 CPU 시간 (0 = 없음)
    u64 requestTimeoutMs = 5000;      // 요청 하나의 응답 대기 (넘으면 강제 종료)
    u64 startupTimeoutMs = 10000;
};

struct WorkerConfig {
    std::filesystem::path executable; // semantoryta-worker
    std::string backend = "lua";
    std::string name = "isolated";
    ResourceLimits scriptLimits = ResourceLimits::restrictedDefaults();
    WorkerProcessLimits process;
    PermissionSet permissions; // Worker 안 컨텍스트의 권한 (기본 없음)
    std::vector<std::string> hostFunctions; // IPC 로 부를 수 있는 호스트 함수 정규 이름 ("game.spawn")
    bool deterministic = false;
    u64 seed = 0;
};

// 호스트 함수 콜백 — Worker 의 스크립트가 hostFunctions 의 이름을 부를 때 (요청한 스레드에서). 권한은 여기서 검사한다
using HostCallFn = std::function<Result<Value>(std::string_view qualifiedName, std::span<const Value> args)>;
using PrintFn = std::function<void(std::string_view text)>;

struct WorkerStats {
    u64 requests = 0;
    u64 bytesSent = 0;
    u64 bytesReceived = 0;
    u64 hostCalls = 0;
    u64 timeouts = 0;
};

class WorkerProcess {
public:
    ~WorkerProcess();
    WorkerProcess(const WorkerProcess&) = delete;
    WorkerProcess& operator=(const WorkerProcess&) = delete;

    [[nodiscard]] static Result<std::unique_ptr<WorkerProcess>> spawn(const WorkerConfig& config, HostCallFn hostCall = {},
                                                                      PrintFn print = {});

    Result<ScriptId> load(std::string_view name, std::string_view code);
    Result<Value> execute(ScriptId script);
    Result<Value> run(std::string_view name, std::string_view code); // load + execute
    Result<Value> call(std::string_view function, std::span<const Value> args = {});
    Result<Value> ping();

    void terminate() noexcept;
    [[nodiscard]] bool alive() const noexcept;
    [[nodiscard]] int exitCode() const noexcept;
    [[nodiscard]] const WorkerStats& stats() const noexcept { return m_stats; }
    [[nodiscard]] const Value& workerInfo() const noexcept { return m_info; }

    struct Impl;

private:
    WorkerProcess();
    Result<Value> request(Value message, u64 timeoutMs);

    std::unique_ptr<Impl> m_impl;
    HostCallFn m_hostCall;
    PrintFn m_print;
    WorkerStats m_stats;
    Value m_info;
    u64 m_requestTimeoutMs = 5000;
    u64 m_nextRequest = 1;
};

// 기본 Worker 실행 파일 경로: 이 프로세스와 같은 폴더의 semantoryta-worker[.exe]
[[nodiscard]] std::filesystem::path defaultWorkerExecutable();

} // namespace semantoryta::isolation
