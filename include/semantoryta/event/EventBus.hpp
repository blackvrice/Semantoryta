#pragma once
// 스크립트 이벤트 (Event 모듈). docs/API.md "Event".
//
// 이름 있는 이벤트 + Value 페이로드. 구독자는 C++ 함수 (스크립트 구독은 Runtime 이 컨텍스트의 함수를 감싸 등록한다 —
// 언어 · 컨텍스트가 달라도 같은 버스를 쓴다: Cross-Language · Cross-Context Event).
//
// 순서 · 재진입 규칙:
//   - 같은 이벤트의 구독자는 priority 큰 것부터, 같으면 구독한 차례 (결정적).
//   - publish (동기) 는 지금 바로 전달한다. 처리 중 다시 publish 하면 깊이가 1 늘고, maxDepth 를 넘으면 LimitExceeded
//     (무한 이벤트 재귀 방지).
//   - enqueue (지연) 는 큐에 넣고 dispatchQueued 가 FIFO 로 전달한다. 전달 중 들어온 이벤트는 다음 dispatchQueued 차례.
//     큐 상한 (maxQueue) 을 넘으면 LimitExceeded.
//   - 처리 중 구독 해제: 그 구독자는 즉시 더 받지 않는다 (지금 도는 전달에서도). 처리 중 새 구독: 다음 전달부터.
//   - 구독자의 실패는 다른 구독자에게 퍼지지 않는다 — errorHandler 로 알리고 다음 구독자로 넘어간다.
//   - unsubscribeOwner(context): 컨텍스트가 없어질 때 그 컨텍스트의 구독을 모두 지운다 (사라진 객체에 전달하지 않는다).
//
// 스레드 안전: enqueue 는 어느 스레드에서나. subscribe · unsubscribe · publish · dispatchQueued 는 버스를 소유한 스레드
// (Runtime 의 갱신 스레드) 만.

#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <semantoryta/core/Error.hpp>
#include <semantoryta/value/Value.hpp>

namespace semantoryta {

struct Event {
    std::string name;
    Value payload;
    ContextId source = 0; // 발행한 컨텍스트 (호스트 = 0)
    u64 sequence = 0;     // 버스가 매긴 차례 (결정적)
};

using EventHandler = std::function<Result<>(const Event&)>;
using EventFilter = std::function<bool(const Event&)>;

struct SubscribeOptions {
    i32 priority = 0;
    ContextId owner = 0; // 구독한 컨텍스트 (호스트 = 0)
    EventFilter filter{}; // false 면 이 구독자에게 전달하지 않는다
};

struct EventBusLimits {
    u32 maxDepth = 16;     // 동기 재진입 깊이
    u32 maxQueue = 65536;  // 지연 큐 길이
    u32 maxSubscribers = 0; // 0 = 무제한
};

struct DispatchReport {
    u32 events = 0;     // 처리한 이벤트 수
    u32 deliveries = 0; // 구독자 호출 수
    u32 failures = 0;   // 실패한 구독자 호출 수
};

class EventBus {
public:
    using ErrorHandler = std::function<void(const Event&, SubscriptionId, const Error&)>;

    explicit EventBus(EventBusLimits limits = {});

    Result<SubscriptionId> subscribe(std::string name, EventHandler handler, SubscribeOptions options = {});
    bool unsubscribe(SubscriptionId id);
    usize unsubscribeOwner(ContextId owner);

    // 동기 전달. 반환 = 전달 결과 (구독자 실패는 report.failures — 오류가 아니다). 깊이 초과 = LimitExceeded
    Result<DispatchReport> publish(Event event);
    // 지연 (스레드 안전)
    Result<> enqueue(Event event);
    // 큐에 있던 이벤트를 전달한다 (maxEvents = 0 이면 지금 있던 것 전부)
    DispatchReport dispatchQueued(usize maxEvents = 0);

    void setErrorHandler(ErrorHandler h) { m_errorHandler = std::move(h); }
    // 모든 이벤트를 구독자보다 먼저 본다 (스케줄러가 이벤트를 기다리는 코루틴 · 인스턴스를 깨운다)
    using Observer = std::function<void(const Event&)>;
    void setObserver(Observer o) { m_observer = std::move(o); }
    [[nodiscard]] usize subscriberCount(std::string_view name) const;
    [[nodiscard]] usize queuedCount() const;
    [[nodiscard]] u32 depth() const noexcept { return m_depth; }
    [[nodiscard]] const EventBusLimits& limits() const noexcept { return m_limits; }

private:
    struct Subscriber {
        SubscriptionId id = 0;
        std::string name;
        EventHandler handler;
        SubscribeOptions options;
        u64 order = 0;
        bool active = true;
    };
    void deliver(const Event& e, DispatchReport& report);
    void compact();

    EventBusLimits m_limits;
    std::vector<Subscriber> m_subscribers; // (priority 큰 것, order) 순
    SubscriptionId m_nextId = 1;
    u64 m_nextOrder = 0;
    u64 m_nextSequence = 1;
    u32 m_depth = 0;
    bool m_needsCompact = false;
    Observer m_observer;
    ErrorHandler m_errorHandler;
    mutable std::mutex m_queueMutex;
    std::deque<Event> m_queue;
};

} // namespace semantoryta
