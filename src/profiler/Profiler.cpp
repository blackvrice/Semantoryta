#include <semantoryta/profiler/Profiler.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <functional>
#include <thread>

#include <semantoryta/serialization/Json.hpp>

namespace semantoryta {

namespace {

struct ProfFrame {
    std::string key; // "category:name"
    std::string name;
    ProfileCategory category;
    u64 startNs;
    u64 childNs;
    std::string stackPath;
};

// 스레드마다, 프로파일러마다 스택 하나
struct ThreadStack {
    const Profiler* owner = nullptr;
    u64 epoch = 0;
    std::vector<ProfFrame> frames;
};
thread_local std::vector<ThreadStack> t_stacks;

ThreadStack* findStack(const Profiler* p) noexcept {
    for (ThreadStack& s : t_stacks) {
        if (s.owner == p) {
            return &s;
        }
    }
    return nullptr;
}

} // namespace

std::string_view profileCategoryName(ProfileCategory c) noexcept {
    constexpr std::array<std::string_view, 7> kNames{"script", "native",    "callback", "cross-context",
                                                     "event",  "scheduler", "compile"};
    const auto i = static_cast<usize>(c);
    return i < kNames.size() ? kNames[i] : std::string_view("?");
}

Profiler::Profiler() : m_startNs(nowNs()) {}

u64 Profiler::nowNs() noexcept {
    return static_cast<u64>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

void Profiler::setEnabled(bool on) noexcept {
    if (on && !m_enabled.load()) {
        std::scoped_lock lock(m_mutex);
        m_startNs = nowNs();
    }
    m_enabled.store(on, std::memory_order_relaxed);
}

void Profiler::setTraceCapacity(usize n) {
    std::scoped_lock lock(m_mutex);
    m_traceCapacity = n;
    if (m_trace.size() > n) {
        m_trace.resize(n);
    }
}

void Profiler::enter(std::string_view name, ProfileCategory category) noexcept {
    if (!enabled()) {
        return;
    }
    try {
        u64 epoch = 0;
        {
            std::scoped_lock lock(m_mutex);
            epoch = m_epoch;
        }
        ThreadStack* st = findStack(this);
        if (st == nullptr) {
            t_stacks.push_back(ThreadStack{this, epoch, {}});
            st = &t_stacks.back();
        }
        if (st->epoch != epoch) {
            st->frames.clear();
            st->epoch = epoch;
        }
        ProfFrame f;
        f.name = std::string(name);
        f.category = category;
        f.key = std::string(profileCategoryName(category)) + ":" + f.name;
        f.startNs = nowNs();
        f.childNs = 0;
        f.stackPath = st->frames.empty() ? f.name : st->frames.back().stackPath + ";" + f.name;
        st->frames.push_back(std::move(f));
    } catch (...) {
        // 메모리 부족 — 프로파일 하나를 잃는다 (실행은 계속)
    }
}

void Profiler::leave() noexcept {
    ThreadStack* st = findStack(this);
    if (st == nullptr || st->frames.empty()) {
        return;
    }
    ProfFrame f = std::move(st->frames.back());
    st->frames.pop_back();
    const u64 dur = nowNs() - f.startNs;
    const u64 self = dur > f.childNs ? dur - f.childNs : 0;
    if (!st->frames.empty()) {
        st->frames.back().childNs += dur;
    }
    try {
        std::scoped_lock lock(m_mutex);
        if (st->epoch != m_epoch) {
            return; // reset 이전에 시작한 구간
        }
        ProfileEntry& pe = m_entries[f.key];
        if (pe.calls == 0) {
            pe.name = f.name;
            pe.category = f.category;
        }
        ++pe.calls;
        pe.inclusiveNs += dur;
        pe.exclusiveNs += self;
        pe.maxNs = std::max(pe.maxNs, dur);
        m_folded[f.stackPath] += self;
        if (m_traceCapacity != 0) {
            if (m_trace.size() < m_traceCapacity) {
                m_trace.push_back(TraceEvent{f.name, f.category, f.startNs, dur,
                                             std::hash<std::thread::id>{}(std::this_thread::get_id())});
            } else {
                ++m_dropped;
            }
        }
    } catch (...) {
    }
}

ProfileReport Profiler::report() const {
    std::scoped_lock lock(m_mutex);
    ProfileReport r;
    for (const auto& [k, e] : m_entries) {
        r.entries.push_back(e);
    }
    std::sort(r.entries.begin(), r.entries.end(),
              [](const ProfileEntry& a, const ProfileEntry& b) { return a.inclusiveNs > b.inclusiveNs; });
    r.totalNs = nowNs() - m_startNs;
    r.droppedEvents = m_dropped;
    return r;
}

void Profiler::reset() {
    std::scoped_lock lock(m_mutex);
    m_entries.clear();
    m_folded.clear();
    m_trace.clear();
    m_dropped = 0;
    m_startNs = nowNs();
    ++m_epoch;
}

std::string Profiler::toChromeTrace() const {
    std::scoped_lock lock(m_mutex);
    std::string s = "{\"traceEvents\":[";
    bool first = true;
    for (const TraceEvent& e : m_trace) {
        if (!first) {
            s += ",";
        }
        first = false;
        const u64 start = e.startNs >= m_startNs ? e.startNs - m_startNs : 0;
        s += std::format(
            "{{\"name\":\"{}\",\"cat\":\"{}\",\"ph\":\"X\",\"ts\":{:.3f},\"dur\":{:.3f},\"pid\":1,\"tid\":{}}}",
            jsonEscape(e.name), profileCategoryName(e.category), static_cast<double>(start) / 1000.0,
            static_cast<double>(e.durationNs) / 1000.0, e.thread % 100000);
    }
    s += "],\"displayTimeUnit\":\"ms\"}";
    return s;
}

std::string Profiler::toFoldedStacks() const {
    std::scoped_lock lock(m_mutex);
    std::vector<std::pair<std::string, u64>> lines(m_folded.begin(), m_folded.end());
    std::sort(lines.begin(), lines.end());
    std::string s;
    for (const auto& [path, ns] : lines) {
        s += std::format("{} {}\n", path, ns);
    }
    return s;
}

std::string Profiler::toText(usize top) const {
    const ProfileReport r = report();
    std::string s =
        std::format("{:<40} {:>10} {:>12} {:>12} {:>10}\n", "name", "calls", "incl(us)", "excl(us)", "category");
    for (usize i = 0; i < r.entries.size() && i < top; ++i) {
        const ProfileEntry& e = r.entries[i];
        s += std::format("{:<40} {:>10} {:>12.1f} {:>12.1f} {:>10}\n", e.name.substr(0, 40), e.calls,
                         static_cast<double>(e.inclusiveNs) / 1000.0, static_cast<double>(e.exclusiveNs) / 1000.0,
                         profileCategoryName(e.category));
    }
    return s;
}

} // namespace semantoryta
