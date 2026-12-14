#include <semantoryta/isolation/Isolation.hpp>

#include <format>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#include <climits>
#endif

#include "ProcessHandle.hpp"

namespace semantoryta::isolation {

IsolationSupport isolationSupport() {
    return detail::platformSupport();
}

Result<> requireIsolation(const IsolationRequirements& req) {
    const IsolationSupport s = isolationSupport();
    std::string missing;
    auto need = [&](bool wanted, bool have, std::string_view what) {
        if (wanted && !have) {
            missing += missing.empty() ? "" : ", ";
            missing += what;
        }
    };
    need(true, s.processIsolation, "process isolation");
    need(req.memoryLimit, s.memoryLimit, "memory limit");
    need(req.cpuTimeLimit, s.cpuTimeLimit, "CPU time limit");
    need(req.noChildProcesses, s.noChildProcesses, "child process restriction");
    need(req.filesystemWriteRestriction, s.filesystemWriteRestriction, "file system write restriction");
    need(req.networkRestriction, s.networkRestriction, "network restriction");
    if (!missing.empty()) {
        return makeError(ErrorCode::IsolationUnavailable,
                         std::format("isolation requirements not available on {}: {} — refusing untrusted code", s.platform,
                                     missing));
    }
    return {};
}

std::filesystem::path defaultWorkerExecutable() {
    std::filesystem::path self;
#if defined(_WIN32)
    std::wstring buf(32768, L'\0');
    const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    buf.resize(n);
    self = buf;
    return self.parent_path() / "semantoryta-worker.exe";
#elif defined(__APPLE__)
    char buf[PATH_MAX];
    uint32_t size = sizeof(buf);
    if (_NSGetExecutablePath(buf, &size) == 0) {
        self = buf;
    }
    return self.parent_path() / "semantoryta-worker";
#else
    std::error_code ec;
    self = std::filesystem::read_symlink("/proc/self/exe", ec);
    return self.parent_path() / "semantoryta-worker";
#endif
}

} // namespace semantoryta::isolation
