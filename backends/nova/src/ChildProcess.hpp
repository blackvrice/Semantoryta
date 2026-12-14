#pragma once
// 신뢰된 도구 (Nova 컴파일러) 실행 — 표준 출력 · 오류를 모으고, 시간 초과 · 취소면 죽인다. 격리가 아니다 (그것은
// semantoryta::isolation).
#include <atomic>
#include <filesystem>
#include <string>
#include <vector>

#include <semantoryta/core/Error.hpp>

namespace semantoryta::backends::nova {

struct ProcessResult {
    int exitCode = -1;
    std::string out;
    std::string err;
    bool timedOut = false;
    bool cancelled = false;
};

// cancel 이 true 가 되면 (다른 스레드) 죽인다. 출력은 각각 maxOutput 바이트까지
[[nodiscard]] Result<ProcessResult> runProcess(const std::filesystem::path& exe, const std::vector<std::string>& args,
                                               const std::filesystem::path& cwd, u64 timeoutMs,
                                               const std::atomic<bool>* cancel, usize maxOutput = usize{4} << 20);

} // namespace semantoryta::backends::nova
