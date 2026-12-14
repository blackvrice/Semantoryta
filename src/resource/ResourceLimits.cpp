#include <semantoryta/resource/ResourceLimits.hpp>

#include <format>

namespace semantoryta {

ResourceLimits ResourceLimits::restrictedDefaults() noexcept {
    ResourceLimits l;
    l.instructions = 10'000'000;
    l.memoryBytes = 32ull << 20;
    l.stackDepth = 200;
    l.wallTimeMs = 1000;
    l.stringBytes = 1u << 20;
    l.arrayLength = 1u << 16;
    l.valueDepth = 32;
    l.modules = 64;
    l.tasks = 256;
    l.coroutines = 256;
    l.eventsPerFrame = 1024;
    l.eventDepth = 8;
    l.objects = 4096;
    l.fileHandles = 0;
    return l;
}

Result<> validateLimitsForTrust(const ResourceLimits& limits, TrustLevel trust) {
    if (limits.valueDepth == 0) {
        return makeError(ErrorCode::InvalidArgument, "ResourceLimits::valueDepth must not be 0");
    }
    if (trust == TrustLevel::Trusted) {
        return {};
    }
    const auto missing = [&](std::string_view what) {
        return makeError(ErrorCode::InvalidArgument,
                         std::format("{} contexts need a non-zero ResourceLimits::{} (untrusted code must be bounded)",
                                     trustLevelName(trust), what));
    };
    if (limits.instructions == 0) {
        return missing("instructions");
    }
    if (limits.memoryBytes == 0) {
        return missing("memoryBytes");
    }
    if (limits.wallTimeMs == 0) {
        return missing("wallTimeMs");
    }
    if (limits.stackDepth == 0) {
        return missing("stackDepth");
    }
    return {};
}

Result<> ResourceTracker::acquire(std::atomic<u32>& counter, u32 limit, std::string_view what) {
    u32 cur = counter.load(std::memory_order_relaxed);
    while (true) {
        if (limit != 0 && cur >= limit) {
            return makeError(ErrorCode::LimitExceeded, std::format("{} limit ({}) reached", what, limit));
        }
        if (counter.compare_exchange_weak(cur, cur + 1, std::memory_order_relaxed)) {
            return {};
        }
    }
}

Result<> ResourceTracker::acquireModule() {
    return acquire(m_modules, m_limits.modules, "module");
}
Result<> ResourceTracker::acquireTask() {
    return acquire(m_tasks, m_limits.tasks, "task");
}
void ResourceTracker::releaseTask() noexcept {
    if (m_tasks.load(std::memory_order_relaxed) > 0) {
        m_tasks.fetch_sub(1, std::memory_order_relaxed);
    }
}
Result<> ResourceTracker::acquireCoroutine() {
    return acquire(m_coroutines, m_limits.coroutines, "coroutine");
}
void ResourceTracker::releaseCoroutine() noexcept {
    if (m_coroutines.load(std::memory_order_relaxed) > 0) {
        m_coroutines.fetch_sub(1, std::memory_order_relaxed);
    }
}
Result<> ResourceTracker::acquireObject() {
    return acquire(m_objects, m_limits.objects, "object");
}
void ResourceTracker::releaseObject() noexcept {
    if (m_objects.load(std::memory_order_relaxed) > 0) {
        m_objects.fetch_sub(1, std::memory_order_relaxed);
    }
}
Result<> ResourceTracker::countEvent() {
    return acquire(m_events, m_limits.eventsPerFrame, "events-per-frame");
}
void ResourceTracker::beginFrame() noexcept {
    m_events.store(0, std::memory_order_relaxed);
}

} // namespace semantoryta
