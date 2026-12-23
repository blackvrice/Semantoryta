#include <semantoryta/event/EventBus.hpp>

#include <algorithm>
#include <format>

namespace semantoryta {

EventBus::EventBus(EventBusLimits limits) : m_limits(limits) {}

Result<SubscriptionId> EventBus::subscribe(std::string name, EventHandler handler, SubscribeOptions options) {
    if (name.empty() || !handler) {
        return makeError(ErrorCode::InvalidArgument, "subscribe needs an event name and a handler");
    }
    if (m_limits.maxSubscribers != 0) {
        usize live = 0;
        for (const Subscriber& s : m_subscribers) {
            live += s.active ? 1 : 0;
        }
        if (live >= m_limits.maxSubscribers) {
            return makeError(ErrorCode::LimitExceeded,
                             std::format("event subscriber limit ({}) reached", m_limits.maxSubscribers));
        }
    }
    Subscriber s;
    s.id = m_nextId++;
    s.name = std::move(name);
    s.handler = std::move(handler);
    s.options = std::move(options);
    s.order = m_nextOrder++;
    // 정렬된 자리에 넣는다 (priority 내림차순, order 오름차순). 전달 중이면 지금 도는 전달은 번호로 거른다 (deliver)
    auto pos = std::upper_bound(m_subscribers.begin(), m_subscribers.end(), s, [](const Subscriber& a,
                                                                                    const Subscriber& b) {
        if (a.options.priority != b.options.priority) {
            return a.options.priority > b.options.priority;
        }
        return a.order < b.order;
    });
    const SubscriptionId id = s.id;
    m_subscribers.insert(pos, std::move(s));
    return id;
}

bool EventBus::unsubscribe(SubscriptionId id) {
    for (Subscriber& s : m_subscribers) {
        if (s.id == id && s.active) {
            s.active = false;
            s.handler = nullptr; // 붙잡은 상태를 바로 놓는다 (컨텍스트 · 객체 수명)
            m_needsCompact = true;
            if (m_depth == 0) {
                compact();
            }
            return true;
        }
    }
    return false;
}

usize EventBus::unsubscribeOwner(ContextId owner) {
    usize n = 0;
    for (Subscriber& s : m_subscribers) {
        if (s.active && s.options.owner == owner) {
            s.active = false;
            s.handler = nullptr;
            ++n;
        }
    }
    if (n != 0) {
        m_needsCompact = true;
        if (m_depth == 0) {
            compact();
        }
    }
    return n;
}

void EventBus::compact() {
    if (!m_needsCompact) {
        return;
    }
    std::erase_if(m_subscribers, [](const Subscriber& s) { return !s.active; });
    m_needsCompact = false;
}

void EventBus::deliver(const Event& e, DispatchReport& report) {
    ++report.events;
    if (m_observer) {
        m_observer(e);
    }
    // 이 전달이 시작될 때 있던 구독자만 (그 뒤에 생긴 것은 order 가 크다)
    const u64 orderLimit = m_nextOrder;
    // 벡터가 처리 중 늘어날 수 있으므로 (재진입 구독) 인덱스로 돌고, 자리 이동은 id 로 확인한다
    std::vector<SubscriptionId> targets;
    for (const Subscriber& s : m_subscribers) {
        if (s.active && s.order < orderLimit && s.name == e.name) {
            targets.push_back(s.id);
        }
    }
    for (SubscriptionId id : targets) {
        auto it = std::find_if(m_subscribers.begin(), m_subscribers.end(),
                               [id](const Subscriber& s) { return s.id == id; });
        if (it == m_subscribers.end() || !it->active) {
            continue; // 처리 중 해제됨
        }
        if (it->options.filter && !it->options.filter(e)) {
            continue;
        }
        EventHandler handler = it->handler; // 처리 중 해제 · 재배치에도 안전하게 복사
        ++report.deliveries;
        Result<> r = handler(e);
        if (!r) {
            ++report.failures;
            if (m_errorHandler) {
                m_errorHandler(e, id, r.error());
            }
        }
    }
}

Result<DispatchReport> EventBus::publish(Event event) {
    if (event.name.empty()) {
        return makeError(ErrorCode::InvalidArgument, "event name is empty");
    }
    if (m_depth >= m_limits.maxDepth) {
        return makeError(ErrorCode::LimitExceeded,
                         std::format("event '{}' nested too deep (max depth {}) — recursive publish?", event.name,
                                     m_limits.maxDepth));
    }
    event.sequence = m_nextSequence++;
    DispatchReport report;
    ++m_depth;
    deliver(event, report);
    --m_depth;
    if (m_depth == 0) {
        compact();
    }
    return report;
}

Result<> EventBus::enqueue(Event event) {
    if (event.name.empty()) {
        return makeError(ErrorCode::InvalidArgument, "event name is empty");
    }
    std::scoped_lock lock(m_queueMutex);
    if (m_queue.size() >= m_limits.maxQueue) {
        return makeError(ErrorCode::LimitExceeded,
                         std::format("event queue limit ({}) reached — dropping '{}'", m_limits.maxQueue, event.name));
    }
    m_queue.push_back(std::move(event));
    return {};
}

DispatchReport EventBus::dispatchQueued(usize maxEvents) {
    std::deque<Event> batch;
    {
        std::scoped_lock lock(m_queueMutex);
        const usize n = maxEvents == 0 ? m_queue.size() : std::min(maxEvents, m_queue.size());
        for (usize i = 0; i < n; ++i) {
            batch.push_back(std::move(m_queue.front()));
            m_queue.pop_front();
        }
    }
    DispatchReport report;
    for (Event& e : batch) {
        e.sequence = m_nextSequence++;
        ++m_depth;
        deliver(e, report);
        --m_depth;
    }
    if (m_depth == 0) {
        compact();
    }
    return report;
}

usize EventBus::subscriberCount(std::string_view name) const {
    usize n = 0;
    for (const Subscriber& s : m_subscribers) {
        n += (s.active && s.name == name) ? usize{1} : usize{0};
    }
    return n;
}

usize EventBus::queuedCount() const {
    std::scoped_lock lock(m_queueMutex);
    return m_queue.size();
}

} // namespace semantoryta
