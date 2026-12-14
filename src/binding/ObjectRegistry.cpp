#include <semantoryta/binding/ObjectRegistry.hpp>

#include <format>

namespace semantoryta {

ObjectRef ObjectRegistry::add(TypeId type, std::shared_ptr<void> object, ContextId owner, bool pinned,
                              Finalizer finalizer) {
    std::scoped_lock lock(m_mutex);
    u32 index = 0;
    if (!m_free.empty()) {
        index = m_free.back();
        m_free.pop_back();
    } else {
        index = static_cast<u32>(m_slots.size());
        m_slots.emplace_back();
    }
    Slot& s = m_slots[index];
    s.object = std::move(object);
    s.finalizer = std::move(finalizer);
    s.type = type;
    s.scriptRefs = 0;
    s.owner = owner;
    s.pinned = pinned;
    s.live = true;
    return ObjectRef{makeId(index, s.generation), type};
}

ObjectRegistry::Slot* ObjectRegistry::slotOf(const ObjectRef& ref) {
    const u64 low = ref.id & 0xFFFFFFFFull;
    if (low == 0 || low > m_slots.size()) {
        return nullptr;
    }
    Slot& s = m_slots[static_cast<usize>(low - 1)];
    if (!s.live || s.generation != static_cast<u32>(ref.id >> 32) || s.type != ref.type) {
        return nullptr;
    }
    return &s;
}

const ObjectRegistry::Slot* ObjectRegistry::slotOf(const ObjectRef& ref) const {
    return const_cast<ObjectRegistry*>(this)->slotOf(ref);
}

Result<std::shared_ptr<void>> ObjectRegistry::get(const ObjectRef& ref, TypeId expectedType) const {
    std::scoped_lock lock(m_mutex);
    const Slot* s = slotOf(ref);
    if (s == nullptr) {
        return makeError(ErrorCode::InvalidHandle,
                         std::format("object handle {} is not valid (destroyed or forged)", ref.id));
    }
    if (expectedType != 0 && s->type != expectedType) {
        return makeError(ErrorCode::TypeError,
                         std::format("object handle {} has type {}, expected {}", ref.id, s->type, expectedType));
    }
    return s->object;
}

bool ObjectRegistry::valid(const ObjectRef& ref) const {
    std::scoped_lock lock(m_mutex);
    return slotOf(ref) != nullptr;
}

std::pair<std::shared_ptr<void>, ObjectRegistry::Finalizer> ObjectRegistry::clearSlot(u32 index) {
    Slot& s = m_slots[index];
    std::pair<std::shared_ptr<void>, Finalizer> out{std::move(s.object), std::move(s.finalizer)};
    s.object.reset();
    s.finalizer = nullptr;
    s.live = false;
    s.scriptRefs = 0;
    ++s.generation;
    if (s.generation == 0) {
        s.generation = 1; // 감싸기 — 0 은 쓰지 않는다
    }
    m_free.push_back(index);
    return out;
}

Result<> ObjectRegistry::destroy(const ObjectRef& ref) {
    std::pair<std::shared_ptr<void>, Finalizer> dead;
    {
        std::scoped_lock lock(m_mutex);
        Slot* s = slotOf(ref);
        if (s == nullptr) {
            return makeError(ErrorCode::InvalidHandle, std::format("object handle {} is not valid", ref.id));
        }
        dead = clearSlot(static_cast<u32>((ref.id & 0xFFFFFFFFull) - 1));
    }
    if (dead.second && dead.first) {
        dead.second(dead.first.get());
    }
    return {};
}

void ObjectRegistry::retain(const ObjectRef& ref) {
    std::scoped_lock lock(m_mutex);
    if (Slot* s = slotOf(ref)) {
        ++s->scriptRefs;
    }
}

void ObjectRegistry::release(const ObjectRef& ref) {
    std::pair<std::shared_ptr<void>, Finalizer> dead;
    {
        std::scoped_lock lock(m_mutex);
        Slot* s = slotOf(ref);
        if (s == nullptr) {
            return;
        }
        if (s->scriptRefs > 0) {
            --s->scriptRefs;
        }
        if (s->scriptRefs == 0 && !s->pinned) {
            dead = clearSlot(static_cast<u32>((ref.id & 0xFFFFFFFFull) - 1));
        }
    }
    if (dead.second && dead.first) {
        dead.second(dead.first.get());
    }
}

void ObjectRegistry::setPinned(const ObjectRef& ref, bool pinned) {
    std::scoped_lock lock(m_mutex);
    if (Slot* s = slotOf(ref)) {
        s->pinned = pinned;
    }
}

usize ObjectRegistry::destroyOwnedBy(ContextId owner) {
    std::vector<std::pair<std::shared_ptr<void>, Finalizer>> dead;
    {
        std::scoped_lock lock(m_mutex);
        for (u32 i = 0; i < m_slots.size(); ++i) {
            if (m_slots[i].live && m_slots[i].owner == owner) {
                dead.push_back(clearSlot(i));
            }
        }
    }
    for (auto& [obj, fin] : dead) {
        if (fin && obj) {
            fin(obj.get());
        }
    }
    return dead.size();
}

usize ObjectRegistry::liveCount() const {
    std::scoped_lock lock(m_mutex);
    usize n = 0;
    for (const Slot& s : m_slots) {
        n += s.live ? 1 : 0;
    }
    return n;
}

usize ObjectRegistry::liveCountOwnedBy(ContextId owner) const {
    std::scoped_lock lock(m_mutex);
    usize n = 0;
    for (const Slot& s : m_slots) {
        n += (s.live && s.owner == owner) ? 1 : 0;
    }
    return n;
}

} // namespace semantoryta
