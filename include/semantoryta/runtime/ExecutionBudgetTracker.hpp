#pragma once
// 스크립트 실행 예산 추적 및 초과 감지 유틸리티 (Runtime 모듈, v0.4.0).
// 제한형/격리형 스크립트의 프레임당 CPU 시간·메모리·호출 횟수 예산을 추적한다.

#include <string>
#include <unordered_map>
#include <vector>

#include <semantoryta/core/Types.hpp>

namespace semantoryta {

/// 스크립트 실행 예산 정책 (0이면 무제한).
struct ScriptBudgetPolicy {
    f64 maxFrameCpuMs = 2.0;
    u64 maxMemoryBytes = 16ull * 1024ull * 1024ull;
    u64 maxHostCallsPerFrame = 1000;
};

/// 단일 스크립트 인스턴스의 프레임 누적 통계.
struct ScriptBudgetUsage {
    InstanceId instanceId = 0;
    f64 cpuMs = 0.0;
    u64 memoryBytes = 0;
    u64 hostCalls = 0;
    u32 budgetViolations = 0;
};

/// 다수 스크립트 인스턴스의 프레임별 실행 예산을 관리하는 추적기.
class ExecutionBudgetTracker {
public:
    explicit ExecutionBudgetTracker(ScriptBudgetPolicy policy = {}) noexcept : m_policy(policy) {}

    [[nodiscard]] const ScriptBudgetPolicy& policy() const noexcept { return m_policy; }
    void setPolicy(ScriptBudgetPolicy policy) noexcept { m_policy = policy; }

    /// 인스턴스의 실행 샘플을 기록하고, 예산 이내이면 true / 초과 시 false를 반환한다.
    bool recordSample(InstanceId id, f64 elapsedMs, u64 currentMemoryBytes, u64 hostCalls = 1) {
        auto& u = m_usage[id];
        u.instanceId = id;
        u.cpuMs += elapsedMs;
        u.memoryBytes = currentMemoryBytes;
        u.hostCalls += hostCalls;

        const bool cpuOver = (m_policy.maxFrameCpuMs > 0.0 && u.cpuMs > m_policy.maxFrameCpuMs);
        const bool memOver = (m_policy.maxMemoryBytes > 0 && u.memoryBytes > m_policy.maxMemoryBytes);
        const bool callOver = (m_policy.maxHostCallsPerFrame > 0 && u.hostCalls > m_policy.maxHostCallsPerFrame);
        if (cpuOver || memOver || callOver) {
            ++u.budgetViolations;
            return false;
        }
        return true;
    }

    /// 프레임 경계에서 CPU 시간 및 호스트 호출 횟수를 초기화한다 (메모리·누적 위반은 유지).
    void beginNewFrame() noexcept {
        for (auto& [_, u] : m_usage) {
            u.cpuMs = 0.0;
            u.hostCalls = 0;
        }
    }

    /// 현재 위반 횟수가 1 이상인 인스턴스 목록을 반환한다.
    [[nodiscard]] std::vector<ScriptBudgetUsage> violators() const {
        std::vector<ScriptBudgetUsage> out;
        for (const auto& [_, u] : m_usage) {
            if (u.budgetViolations > 0) {
                out.push_back(u);
            }
        }
        return out;
    }

    [[nodiscard]] const ScriptBudgetUsage* find(InstanceId id) const {
        auto it = m_usage.find(id);
        return it == m_usage.end() ? nullptr : &it->second;
    }

    void clear() noexcept { m_usage.clear(); }

private:
    ScriptBudgetPolicy m_policy{};
    std::unordered_map<InstanceId, ScriptBudgetUsage> m_usage;
};

} // namespace semantoryta
