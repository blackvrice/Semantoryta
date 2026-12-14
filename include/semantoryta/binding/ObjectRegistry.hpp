#pragma once
// 네이티브 객체 등록부 (Binding 모듈). 스크립트에 넘긴 C++ 객체를 (칸 · 세대) 핸들로만 가리킨다 — 포인터를 내보내지 않는다.
//
// - add: 객체를 넣고 ObjectRef 를 돌려준다. 객체는 std::shared_ptr 로 붙잡는다 (호스트가 함께 가질 수 있다).
// - get: 핸들의 세대 · 타입이 맞을 때만 객체. 지운 객체 · 위조 핸들 · 다른 타입 = InvalidHandle (해제 후 사용 방지).
// - 스크립트 참조 수: 백엔드가 스크립트 쪽 참조를 만들 때 retain, GC 로 거둘 때 release. 참조 0 이고 pinned 가 아니면 지운다.
// - destroy: 호스트가 명시적으로 지운다 (스크립트가 아직 핸들을 가져도 그 뒤 접근은 InvalidHandle).
// - destroyOwnedBy: 컨텍스트가 없어질 때 그 컨텍스트가 만든 객체를 지운다.
//
// 스레드 안전: 모든 메서드가 내부 뮤텍스 — 여러 스레드가 동시에 써도 된다. get 이 돌려준 shared_ptr 은 지워진 뒤에도
// 그 호출 동안 살아 있다 (실행 중인 네이티브 함수가 지워진 객체를 해제된 메모리로 보지 않는다).

#include <functional>
#include <memory>
#include <mutex>
#include <vector>

#include <semantoryta/core/Error.hpp>
#include <semantoryta/value/Value.hpp>

namespace semantoryta {

class ObjectRegistry {
public:
    using Finalizer = std::function<void(void*)>;

    ObjectRef add(TypeId type, std::shared_ptr<void> object, ContextId owner, bool pinned = false,
                  Finalizer finalizer = {});
    [[nodiscard]] Result<std::shared_ptr<void>> get(const ObjectRef& ref, TypeId expectedType) const;
    [[nodiscard]] bool valid(const ObjectRef& ref) const;
    Result<> destroy(const ObjectRef& ref);
    void retain(const ObjectRef& ref);
    void release(const ObjectRef& ref);
    void setPinned(const ObjectRef& ref, bool pinned);
    usize destroyOwnedBy(ContextId owner);
    [[nodiscard]] usize liveCount() const;
    [[nodiscard]] usize liveCountOwnedBy(ContextId owner) const;

private:
    struct Slot {
        std::shared_ptr<void> object;
        Finalizer finalizer;
        TypeId type = 0;
        u32 generation = 1;
        u32 scriptRefs = 0;
        ContextId owner = 0;
        bool pinned = false;
        bool live = false;
    };
    static u64 makeId(u32 index, u32 generation) noexcept {
        return (static_cast<u64>(generation) << 32) | static_cast<u64>(index + 1);
    }
    Slot* slotOf(const ObjectRef& ref);
    const Slot* slotOf(const ObjectRef& ref) const;
    // 뮤텍스를 쥔 채 칸을 비운다 — 객체 소멸 · finalizer 는 뮤텍스 밖에서 (돌려준 것을 부른 쪽이 놓는다)
    std::pair<std::shared_ptr<void>, Finalizer> clearSlot(u32 index);

    mutable std::mutex m_mutex;
    std::vector<Slot> m_slots;
    std::vector<u32> m_free;
};

} // namespace semantoryta
