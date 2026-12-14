#include "ChildProcess.hpp"

#include <chrono>
#include <format>
#include <thread>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace semantoryta::backends::nova {

#if defined(_WIN32)

namespace {

std::wstring widen(const std::string& s) {
    if (s.empty()) {
        return {};
    }
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

// CommandLineToArgvW 규칙의 따옴표
void appendQuoted(std::wstring& cmd, const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        cmd += arg;
        return;
    }
    cmd.push_back(L'"');
    for (auto it = arg.begin();; ++it) {
        unsigned slashes = 0;
        while (it != arg.end() && *it == L'\\') {
            ++it;
            ++slashes;
        }
        if (it == arg.end()) {
            cmd.append(slashes * 2, L'\\');
            break;
        }
        if (*it == L'"') {
            cmd.append(slashes * 2 + 1, L'\\');
        } else {
            cmd.append(slashes, L'\\');
        }
        cmd.push_back(*it);
    }
    cmd.push_back(L'"');
}

void drain(HANDLE h, std::string& out, usize max) {
    char buf[8192];
    DWORD n = 0;
    while (ReadFile(h, buf, sizeof(buf), &n, nullptr) && n > 0) {
        if (out.size() < max) {
            out.append(buf, std::min<usize>(n, max - out.size()));
        }
    }
}

} // namespace

Result<ProcessResult> runProcess(const std::filesystem::path& exe, const std::vector<std::string>& args,
                                 const std::filesystem::path& cwd, u64 timeoutMs, const std::atomic<bool>* cancel,
                                 usize maxOutput) {
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE outR = nullptr, outW = nullptr, errR = nullptr, errW = nullptr;
    if (!CreatePipe(&outR, &outW, &sa, 0) || !CreatePipe(&errR, &errW, &sa, 0)) {
        return makeError(ErrorCode::IoError, "CreatePipe failed");
    }
    SetHandleInformation(outR, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(errR, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);

    std::wstring cmd;
    appendQuoted(cmd, exe.wstring());
    for (const auto& a : args) {
        cmd.push_back(L' ');
        appendQuoted(cmd, widen(a));
    }
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nul;
    si.hStdOutput = outW;
    si.hStdError = errW;
    PROCESS_INFORMATION pi{};
    const std::wstring dir = cwd.wstring();
    const BOOL ok = CreateProcessW(exe.wstring().c_str(), cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                                   dir.empty() ? nullptr : dir.c_str(), &si, &pi);
    CloseHandle(outW);
    CloseHandle(errW);
    if (nul != INVALID_HANDLE_VALUE) {
        CloseHandle(nul);
    }
    if (!ok) {
        const DWORD e = GetLastError();
        CloseHandle(outR);
        CloseHandle(errR);
        return makeError(ErrorCode::NotFound, std::format("cannot start '{}' (Win32 error {})", exe.filename().string(), e));
    }
    CloseHandle(pi.hThread);
    ProcessResult res;
    std::thread tOut([&] { drain(outR, res.out, maxOutput); });
    std::thread tErr([&] { drain(errR, res.err, maxOutput); });
    const auto start = std::chrono::steady_clock::now();
    for (;;) {
        if (WaitForSingleObject(pi.hProcess, 20) == WAIT_OBJECT_0) {
            break;
        }
        if (cancel != nullptr && cancel->load()) {
            res.cancelled = true;
            TerminateProcess(pi.hProcess, 1);
        } else if (timeoutMs != 0 && std::chrono::steady_clock::now() - start > std::chrono::milliseconds(timeoutMs)) {
            res.timedOut = true;
            TerminateProcess(pi.hProcess, 1);
        }
    }
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    res.exitCode = static_cast<int>(code);
    CloseHandle(pi.hProcess);
    tOut.join();
    tErr.join();
    CloseHandle(outR);
    CloseHandle(errR);
    return res;
}

#else

Result<ProcessResult> runProcess(const std::filesystem::path& exe, const std::vector<std::string>& args,
                                 const std::filesystem::path& cwd, u64 timeoutMs, const std::atomic<bool>* cancel,
                                 usize maxOutput) {
    int outP[2], errP[2];
    if (pipe(outP) != 0 || pipe(errP) != 0) {
        return makeError(ErrorCode::IoError, "pipe failed");
    }
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&fa, outP[1], 1);
    posix_spawn_file_actions_adddup2(&fa, errP[1], 2);
    posix_spawn_file_actions_addclose(&fa, outP[0]);
    posix_spawn_file_actions_addclose(&fa, errP[0]);
    // 작업 폴더: posix_spawn_file_actions_addchdir_np 가 없는 플랫폼이 있어 절대 경로만 넘긴다 (cwd 는 인자로 이미 절대)
    (void)cwd;
    std::vector<std::string> store;
    store.push_back(exe.string());
    for (const auto& a : args) {
        store.push_back(a);
    }
    std::vector<char*> argv;
    for (auto& s : store) {
        argv.push_back(s.data());
    }
    argv.push_back(nullptr);
    pid_t pid = -1;
    const int rc = posix_spawn(&pid, store[0].c_str(), &fa, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    close(outP[1]);
    close(errP[1]);
    if (rc != 0) {
        close(outP[0]);
        close(errP[0]);
        return makeError(ErrorCode::NotFound, std::format("cannot start '{}': {}", exe.filename().string(), std::strerror(rc)));
    }
    ProcessResult res;
    pollfd fds[2] = {{outP[0], POLLIN, 0}, {errP[0], POLLIN, 0}};
    std::string* sinks[2] = {&res.out, &res.err};
    int open = 2;
    const auto start = std::chrono::steady_clock::now();
    bool killed = false;
    while (open > 0) {
        poll(fds, 2, 20);
        for (int i = 0; i < 2; ++i) {
            if (fds[i].fd >= 0 && (fds[i].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
                char buf[8192];
                const ssize_t n = read(fds[i].fd, buf, sizeof(buf));
                if (n <= 0) {
                    close(fds[i].fd);
                    fds[i].fd = -1;
                    --open;
                } else if (sinks[i]->size() < maxOutput) {
                    sinks[i]->append(buf, std::min<usize>(static_cast<usize>(n), maxOutput - sinks[i]->size()));
                }
            }
        }
        if (!killed && cancel != nullptr && cancel->load()) {
            res.cancelled = killed = true;
            kill(pid, SIGKILL);
        } else if (!killed && timeoutMs != 0 &&
                   std::chrono::steady_clock::now() - start > std::chrono::milliseconds(timeoutMs)) {
            res.timedOut = killed = true;
            kill(pid, SIGKILL);
        }
    }
    int status = 0;
    waitpid(pid, &status, 0);
    res.exitCode = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + (WIFSIGNALED(status) ? WTERMSIG(status) : 0);
    return res;
}

#endif

} // namespace semantoryta::backends::nova
