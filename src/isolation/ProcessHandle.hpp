#pragma once
// 플랫폼별 Worker 프로세스 (내부). windows/WorkerProcess.cpp · posix/WorkerProcess.cpp 가 구현한다.

#include <filesystem>
#include <memory>

#include <semantoryta/isolation/Isolation.hpp>

namespace semantoryta::isolation::detail {

class ProcessHandle {
public:
    virtual ~ProcessHandle() = default;
    // 표준 입력으로 (막힐 수 있다 — 프로세스가 죽으면 false)
    virtual bool write(const u8* data, usize size) = 0;
    // 표준 출력에서 1 바이트 이상 (막힌다). 0 = EOF · 오류. kill() 하면 풀린다
    virtual i64 readSome(u8* data, usize size) = 0;
    virtual void kill() noexcept = 0;
    [[nodiscard]] virtual bool alive() const noexcept = 0;
    [[nodiscard]] virtual int exitCode() const noexcept = 0;
};

// OS 제한을 걸고 실행한다 (Isolation.hpp 머리말)
[[nodiscard]] Result<std::unique_ptr<ProcessHandle>> launchWorker(const std::filesystem::path& exe,
                                                                  const WorkerProcessLimits& limits);
[[nodiscard]] IsolationSupport platformSupport();

} // namespace semantoryta::isolation::detail
