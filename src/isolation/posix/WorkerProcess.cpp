// POSIX Worker 프로세스 (Linux · macOS): socketpair 표준 입출력 + setrlimit + 빈 환경 + 다른 fd 닫기
// (+ Linux: PR_SET_NO_NEW_PRIVS · PR_SET_PDEATHSIG). [플랫폼 검증 안 됨 — 이 파일은 Windows 에서 빌드되지 않는다]
#include <cerrno>
#include <csignal>
#include <cstring>
#include <format>
#include <string>

#include <fcntl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__linux__)
#include <sys/prctl.h>
#endif

#include "../ProcessHandle.hpp"

namespace semantoryta::isolation::detail {

namespace {

#if defined(MSG_NOSIGNAL)
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

// ASan · TSan 은 수 TB 의 섀도 주소 공간을 예약한다 → RLIMIT_AS 를 걸면 worker 가 시작도 못 한다. TSan 은 시작할 때
// 임시 파일도 쓴다 (RLIMIT_FSIZE=0 이면 SIGXFSZ). 계측 빌드에서만 두 한도를 뺀다
// (worker 는 호스트와 같은 옵션으로 빌드된다). 스크립트 메모리 한도 (백엔드) 는 그대로 걸린다.
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
constexpr bool kInstrumented = true;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
constexpr bool kInstrumented = true;
#else
constexpr bool kInstrumented = false;
#endif
#else
constexpr bool kInstrumented = false;
#endif

class PosixProcess final : public ProcessHandle {
public:
    pid_t pid = -1;
    int fd = -1; // 양방향 소켓 (자식의 stdin · stdout)
    mutable int status = 0;
    mutable bool reaped = false;

    ~PosixProcess() override {
        kill();
        if (fd >= 0) {
            ::close(fd);
        }
    }
    bool write(const u8* data, usize size) override {
        while (size > 0) {
            const ssize_t n = ::send(fd, data, size, kSendFlags);
            if (n < 0 && errno == EINTR) {
                continue;
            }
            if (n <= 0) {
                return false;
            }
            data += n;
            size -= static_cast<usize>(n);
        }
        return true;
    }
    i64 readSome(u8* data, usize size) override {
        for (;;) {
            const ssize_t n = ::recv(fd, data, size, 0);
            if (n < 0 && errno == EINTR) {
                continue;
            }
            return n < 0 ? 0 : static_cast<i64>(n);
        }
    }
    void kill() noexcept override {
        if (pid > 0 && !reaped) {
            ::kill(pid, SIGKILL);
            if (fd >= 0) {
                ::shutdown(fd, SHUT_RDWR); // 읽기 스레드를 깨운다
            }
            int st = 0;
            if (::waitpid(pid, &st, 0) == pid) {
                status = st;
                reaped = true;
            }
        }
    }
    [[nodiscard]] bool alive() const noexcept override {
        if (pid <= 0 || reaped) {
            return false;
        }
        int st = 0;
        const pid_t r = ::waitpid(pid, &st, WNOHANG);
        if (r == pid) {
            status = st;
            reaped = true;
            return false;
        }
        return r == 0;
    }
    [[nodiscard]] int exitCode() const noexcept override {
        (void)alive();
        if (!reaped) {
            return -1;
        }
        if (WIFEXITED(status)) {
            return WEXITSTATUS(status);
        }
        if (WIFSIGNALED(status)) {
            return 128 + WTERMSIG(status);
        }
        return -1;
    }
};

} // namespace

IsolationSupport platformSupport() {
    IsolationSupport s;
#if defined(__linux__)
    s.platform = "linux";
    s.privilegeDrop = true; // PR_SET_NO_NEW_PRIVS
#elif defined(__APPLE__)
    s.platform = "macos";
#else
    s.platform = "posix";
#endif
    s.processIsolation = true;
    s.memoryLimit = true;  // RLIMIT_AS (macOS 는 RLIMIT_AS 를 제대로 강제하지 않을 수 있다 — 검증 안 됨)
    s.cpuTimeLimit = true; // RLIMIT_CPU (초 단위로 올림)
    s.noChildProcesses = false; // RLIMIT_NPROC 는 사용자 단위라 쓰지 않는다
    s.filesystemWriteRestriction = false; // RLIMIT_FSIZE=0 은 파일 크기만 막는다 (생성 · 삭제는 못 막는다)
    s.filesystemReadRestriction = false;
    s.networkRestriction = false;
    s.notes = "setrlimit (AS, CPU, FSIZE=0, NOFILE, CORE=0), empty environment, closed descriptors, "
              "no_new_privs + parent-death SIGKILL on Linux. Not restricted: file system, network, child processes "
              "(no seccomp/namespaces/sandbox-exec). Not verified on this platform.";
    return s;
}

Result<std::unique_ptr<ProcessHandle>> launchWorker(const std::filesystem::path& exe, const WorkerProcessLimits& limits) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(exe, ec)) {
        return makeError(ErrorCode::NotFound, std::format("worker executable not found: {}", exe.filename().string()));
    }
    int sv[2];
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
        return makeError(ErrorCode::IsolationUnavailable, std::format("socketpair failed: {}", std::strerror(errno)));
    }
#if defined(SO_NOSIGPIPE)
    int one = 1;
    ::setsockopt(sv[0], SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    ::fcntl(sv[0], F_SETFD, FD_CLOEXEC);
    const std::string path = exe.string();
    const std::string dir = exe.parent_path().string();
    // fork 뒤에는 async-signal-safe 호출만 — 미리 만들어 둔다
    char* const argv[] = {const_cast<char*>(path.c_str()), const_cast<char*>("--worker"), nullptr};
    char* const envp[] = {nullptr};
    const int devnull = ::open("/dev/null", O_WRONLY | O_CLOEXEC);
    const rlim_t memLimit = static_cast<rlim_t>(limits.memoryBytes);
    const rlim_t cpuLimit = static_cast<rlim_t>((limits.cpuTimeMs + 999) / 1000);
#if defined(__linux__)
    const pid_t parent = ::getpid();
#endif

    const pid_t pid = ::fork();
    if (pid < 0) {
        const int err = errno;
        ::close(sv[0]);
        ::close(sv[1]);
        if (devnull >= 0) {
            ::close(devnull);
        }
        return makeError(ErrorCode::IsolationUnavailable, std::format("fork failed: {}", std::strerror(err)));
    }
    if (pid == 0) {
#if defined(__linux__)
        ::prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (::getppid() != parent) {
            ::_exit(127);
        }
        ::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
#endif
        ::setsid();
        ::dup2(sv[1], 0);
        ::dup2(sv[1], 1);
        if (devnull >= 0) {
            ::dup2(devnull, 2);
        }
        const int maxFd = static_cast<int>(::sysconf(_SC_OPEN_MAX));
        for (int f = 3; f < (maxFd > 0 ? maxFd : 1024); ++f) {
            ::close(f);
        }
        struct rlimit rl;
        if (!kInstrumented && memLimit != 0) {
            rl.rlim_cur = rl.rlim_max = memLimit;
            ::setrlimit(RLIMIT_AS, &rl);
        }
        if (cpuLimit != 0) {
            rl.rlim_cur = rl.rlim_max = cpuLimit;
            ::setrlimit(RLIMIT_CPU, &rl);
        }
        rl.rlim_cur = rl.rlim_max = 0;
        if (!kInstrumented) {
            ::setrlimit(RLIMIT_FSIZE, &rl);
        }
        ::setrlimit(RLIMIT_CORE, &rl);
        rl.rlim_cur = rl.rlim_max = 32;
        ::setrlimit(RLIMIT_NOFILE, &rl);
        if (::chdir(dir.c_str()) != 0) {
            ::_exit(126);
        }
        ::execve(path.c_str(), argv, envp);
        ::_exit(127);
    }
    ::close(sv[1]);
    if (devnull >= 0) {
        ::close(devnull);
    }
    auto proc = std::make_unique<PosixProcess>();
    proc->pid = pid;
    proc->fd = sv[0];
    return std::unique_ptr<ProcessHandle>(std::move(proc));
}

} // namespace semantoryta::isolation::detail
