// Windows Worker 프로세스: Job Object + 제한 토큰 (특권 제거) + 낮은 무결성 수준 + 상속 핸들 목록 + 최소 환경.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <sddl.h>

#include <format>
#include <string>
#include <vector>

#include "../ProcessHandle.hpp"

namespace semantoryta::isolation::detail {

namespace {

struct Handle {
    HANDLE h = nullptr;
    Handle() = default;
    explicit Handle(HANDLE v) : h(v == INVALID_HANDLE_VALUE ? nullptr : v) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& o) noexcept : h(o.h) { o.h = nullptr; }
    Handle& operator=(Handle&& o) noexcept {
        reset();
        h = o.h;
        o.h = nullptr;
        return *this;
    }
    ~Handle() { reset(); }
    void reset() noexcept {
        if (h != nullptr) {
            CloseHandle(h);
            h = nullptr;
        }
    }
    explicit operator bool() const noexcept { return h != nullptr; }
};

Error winError(std::string_view what) {
    const DWORD code = GetLastError();
    return Error{ErrorCode::IsolationUnavailable, std::format("{} failed (Win32 error {})", what, code), {}, {}, {}};
}

class WindowsProcess final : public ProcessHandle {
public:
    Handle job;
    Handle process;
    Handle stdinWrite;
    Handle stdoutRead;

    ~WindowsProcess() override { kill(); }

    bool write(const u8* data, usize size) override {
        while (size > 0) {
            DWORD written = 0;
            const DWORD chunk = static_cast<DWORD>(std::min<usize>(size, 1u << 20));
            if (!WriteFile(stdinWrite.h, data, chunk, &written, nullptr) || written == 0) {
                return false;
            }
            data += written;
            size -= written;
        }
        return true;
    }
    i64 readSome(u8* data, usize size) override {
        DWORD got = 0;
        if (!ReadFile(stdoutRead.h, data, static_cast<DWORD>(std::min<usize>(size, 1u << 20)), &got, nullptr)) {
            return 0;
        }
        return static_cast<i64>(got);
    }
    void kill() noexcept override {
        if (job) {
            TerminateJobObject(job.h, 0xDEAD);
        } else if (process) {
            TerminateProcess(process.h, 0xDEAD);
        }
        if (process) {
            WaitForSingleObject(process.h, 5000);
        }
    }
    [[nodiscard]] bool alive() const noexcept override {
        return process && WaitForSingleObject(process.h, 0) == WAIT_TIMEOUT;
    }
    [[nodiscard]] int exitCode() const noexcept override {
        DWORD code = 0;
        if (!process || !GetExitCodeProcess(process.h, &code) || code == STILL_ACTIVE) {
            return -1;
        }
        return static_cast<int>(code);
    }
};

// 모든 특권을 뗀 제한 토큰 + 낮은 무결성 수준 (중간 무결성 객체 — 사용자 파일 · 레지스트리 — 에 쓸 수 없다)
Result<Handle> makeRestrictedToken() {
    HANDLE raw = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(),
                          TOKEN_DUPLICATE | TOKEN_ASSIGN_PRIMARY | TOKEN_QUERY | TOKEN_ADJUST_DEFAULT, &raw)) {
        return std::unexpected(winError("OpenProcessToken"));
    }
    Handle self(raw);
    HANDLE restricted = nullptr;
    if (!CreateRestrictedToken(self.h, DISABLE_MAX_PRIVILEGE, 0, nullptr, 0, nullptr, 0, nullptr, &restricted)) {
        return std::unexpected(winError("CreateRestrictedToken"));
    }
    Handle token(restricted);
    PSID lowSid = nullptr;
    if (!ConvertStringSidToSidW(L"S-1-16-4096", &lowSid)) { // Low Mandatory Level
        return std::unexpected(winError("ConvertStringSidToSid"));
    }
    TOKEN_MANDATORY_LABEL label{};
    label.Label.Attributes = SE_GROUP_INTEGRITY;
    label.Label.Sid = lowSid;
    const BOOL ok = SetTokenInformation(token.h, TokenIntegrityLevel, &label,
                                        static_cast<DWORD>(sizeof(label) + GetLengthSid(lowSid)));
    LocalFree(lowSid);
    if (!ok) {
        return std::unexpected(winError("SetTokenInformation(TokenIntegrityLevel)"));
    }
    return token;
}

Result<Handle> makeJob(const WorkerProcessLimits& limits) {
    Handle job(CreateJobObjectW(nullptr, nullptr));
    if (!job) {
        return std::unexpected(winError("CreateJobObject"));
    }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION ext{};
    ext.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_ACTIVE_PROCESS |
                                           JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
    ext.BasicLimitInformation.ActiveProcessLimit = 1; // 자식 프로세스 금지
#if !defined(__SANITIZE_ADDRESS__)
    // ASan 런타임은 Job 메모리 한도에서 섀도 메모리를 커밋하지 못하면 끝나지 않고 멈춘다 → 계측 빌드에서만 뺀다 (POSIX 와 같다).
    // 스크립트 메모리 한도 (백엔드) 는 그대로 걸린다.
    if (limits.memoryBytes != 0) {
        ext.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_PROCESS_MEMORY;
        ext.ProcessMemoryLimit = static_cast<SIZE_T>(limits.memoryBytes);
    }
#endif
    if (limits.cpuTimeMs != 0) {
        ext.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_PROCESS_TIME;
        ext.BasicLimitInformation.PerProcessUserTimeLimit.QuadPart = static_cast<LONGLONG>(limits.cpuTimeMs) * 10000;
    }
    if (!SetInformationJobObject(job.h, JobObjectExtendedLimitInformation, &ext, sizeof(ext))) {
        return std::unexpected(winError("SetInformationJobObject(limits)"));
    }
    JOBOBJECT_BASIC_UI_RESTRICTIONS ui{};
    ui.UIRestrictionsClass = JOB_OBJECT_UILIMIT_DESKTOP | JOB_OBJECT_UILIMIT_DISPLAYSETTINGS |
                             JOB_OBJECT_UILIMIT_EXITWINDOWS | JOB_OBJECT_UILIMIT_GLOBALATOMS |
                             JOB_OBJECT_UILIMIT_HANDLES | JOB_OBJECT_UILIMIT_READCLIPBOARD |
                             JOB_OBJECT_UILIMIT_SYSTEMPARAMETERS | JOB_OBJECT_UILIMIT_WRITECLIPBOARD;
    if (!SetInformationJobObject(job.h, JobObjectBasicUIRestrictions, &ui, sizeof(ui))) {
        return std::unexpected(winError("SetInformationJobObject(UI)"));
    }
    return job;
}

} // namespace

IsolationSupport platformSupport() {
    IsolationSupport s;
    s.platform = "windows";
    s.processIsolation = true;
    s.memoryLimit = true;
    s.cpuTimeLimit = true;
    s.noChildProcesses = true;
    s.filesystemWriteRestriction = true; // 낮은 무결성 수준: 중간 무결성 (일반 사용자 파일) 쓰기 차단
    s.filesystemReadRestriction = false; // 읽기는 막지 않는다 (AppContainer 미구현)
    s.networkRestriction = false;        // 네트워크는 OS 수준에서 막지 않는다 (AppContainer 미구현)
    s.privilegeDrop = true;
    s.notes = "Job Object (memory, CPU time, 1 process, UI limits, kill on close), restricted token without privileges, "
              "low integrity level, explicit handle inheritance list, minimal environment. Not restricted: file reads, "
              "network (no AppContainer).";
    return s;
}

Result<std::unique_ptr<ProcessHandle>> launchWorker(const std::filesystem::path& exe, const WorkerProcessLimits& limits) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(exe, ec)) {
        return makeError(ErrorCode::NotFound, std::format("worker executable not found: {}", exe.filename().string()));
    }
    auto proc = std::make_unique<WindowsProcess>();

    SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE inR = nullptr, inW = nullptr, outR = nullptr, outW = nullptr;
    if (!CreatePipe(&inR, &inW, &sa, 1u << 20)) {
        return std::unexpected(winError("CreatePipe(stdin)"));
    }
    Handle childIn(inR);
    proc->stdinWrite = Handle(inW);
    if (!CreatePipe(&outR, &outW, &sa, 1u << 20)) {
        return std::unexpected(winError("CreatePipe(stdout)"));
    }
    proc->stdoutRead = Handle(outR);
    Handle childOut(outW);
    // 부모 쪽 끝은 상속하지 않는다
    SetHandleInformation(proc->stdinWrite.h, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(proc->stdoutRead.h, HANDLE_FLAG_INHERIT, 0);
    Handle childErr(CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr));
    if (!childErr) {
        return std::unexpected(winError("CreateFile(NUL)"));
    }

    auto token = makeRestrictedToken();
    if (!token) {
        return std::unexpected(token.error());
    }
    auto job = makeJob(limits);
    if (!job) {
        return std::unexpected(job.error());
    }
    proc->job = std::move(*job);

    // 상속 핸들 목록 = 표준 입출력 세 개만
    HANDLE inherit[3] = {childIn.h, childOut.h, childErr.h};
    SIZE_T attrSize = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
    std::vector<u8> attrBuf(attrSize);
    auto* attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrBuf.data());
    if (!InitializeProcThreadAttributeList(attrs, 1, 0, &attrSize)) {
        return std::unexpected(winError("InitializeProcThreadAttributeList"));
    }
    struct AttrGuard {
        LPPROC_THREAD_ATTRIBUTE_LIST a;
        ~AttrGuard() { DeleteProcThreadAttributeList(a); }
    } attrGuard{attrs};
    if (!UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, sizeof(inherit), nullptr, nullptr)) {
        return std::unexpected(winError("UpdateProcThreadAttribute"));
    }

    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = childIn.h;
    si.StartupInfo.hStdOutput = childOut.h;
    si.StartupInfo.hStdError = childErr.h;
    si.lpAttributeList = attrs;

    // 최소 환경: SystemRoot 만 (시스템 DLL 로드에 필요). 호스트 환경 변수는 넘기지 않는다
    std::wstring env;
    wchar_t sysRoot[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"SystemRoot", sysRoot, MAX_PATH) > 0) {
        env += L"SystemRoot=";
        env += sysRoot;
        env.push_back(L'\0');
    }
    env.push_back(L'\0');
    env.push_back(L'\0');

    std::wstring cmd = L"\"" + exe.wstring() + L"\" --worker";
    const std::wstring cwd = exe.parent_path().wstring();
    PROCESS_INFORMATION pi{};
    const DWORD flags = CREATE_SUSPENDED | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT |
                        CREATE_BREAKAWAY_FROM_JOB;
    BOOL created = CreateProcessAsUserW(token->h, exe.wstring().c_str(), cmd.data(), nullptr, nullptr, TRUE, flags,
                                        env.data(), cwd.c_str(), &si.StartupInfo, &pi);
    if (!created && GetLastError() == ERROR_ACCESS_DENIED) {
        // 호스트가 breakaway 를 허락하지 않는 작업 안에서 돌면 (CI 등) 중첩 작업으로
        created = CreateProcessAsUserW(token->h, exe.wstring().c_str(), cmd.data(), nullptr, nullptr, TRUE,
                                       flags & ~static_cast<DWORD>(CREATE_BREAKAWAY_FROM_JOB), env.data(), cwd.c_str(),
                                       &si.StartupInfo, &pi);
    }
    if (!created) {
        return std::unexpected(winError("CreateProcessAsUser"));
    }
    Handle thread(pi.hThread);
    proc->process = Handle(pi.hProcess);
    if (!AssignProcessToJobObject(proc->job.h, proc->process.h)) {
        Error e = winError("AssignProcessToJobObject");
        TerminateProcess(proc->process.h, 1);
        return std::unexpected(std::move(e));
    }
    ResumeThread(thread.h);
    // 자식 쪽 끝을 닫아야 자식이 죽을 때 ReadFile 이 EOF 를 받는다 (Handle 소멸자가 닫는다)
    return std::unique_ptr<ProcessHandle>(std::move(proc));
}

} // namespace semantoryta::isolation::detail
