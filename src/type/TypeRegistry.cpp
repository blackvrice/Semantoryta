#include <semantoryta/type/TypeRegistry.hpp>

#include <format>
#include <mutex>

namespace semantoryta {

TypeRegistry::TypeRegistry() {
    for (usize i = 0; i <= static_cast<usize>(kLastValueType); ++i) {
        TypeInfo t;
        t.builtin = static_cast<ValueType>(i);
        t.id = builtinTypeId(t.builtin);
        t.kind = TypeKind::Builtin;
        t.name = std::string(valueTypeName(t.builtin));
        m_byName.emplace(t.name, t.id);
        m_types.push_back(std::move(t));
    }
}

Result<TypeId> TypeRegistry::add(TypeInfo info) {
    if (info.name.empty()) {
        return makeError(ErrorCode::InvalidArgument, "type name is empty");
    }
    std::unique_lock lock(m_mutex);
    if (m_byName.contains(info.name)) {
        return makeError(ErrorCode::AlreadyExists, std::format("type '{}' is already registered", info.name));
    }
    info.id = kFirstUserTypeId + static_cast<TypeId>(m_user.size());
    m_byName.emplace(info.name, info.id);
    const TypeId id = info.id;
    m_user.push_back(std::move(info));
    return id;
}

Result<TypeId> TypeRegistry::addClass(std::string name, std::string module, std::string doc) {
    TypeInfo t;
    t.kind = TypeKind::Class;
    t.name = std::move(name);
    t.module = std::move(module);
    t.doc = std::move(doc);
    return add(std::move(t));
}

Result<TypeId> TypeRegistry::addEnum(std::string name, std::vector<EnumeratorInfo> enumerators, std::string module,
                                     std::string doc) {
    TypeInfo t;
    t.kind = TypeKind::Enum;
    t.name = std::move(name);
    t.module = std::move(module);
    t.doc = std::move(doc);
    t.enumerators = std::move(enumerators);
    return add(std::move(t));
}

Result<TypeId> TypeRegistry::addValueType(std::string name, std::string module, std::string doc) {
    TypeInfo t;
    t.kind = TypeKind::ValueType;
    t.name = std::move(name);
    t.module = std::move(module);
    t.doc = std::move(doc);
    return add(std::move(t));
}

std::optional<TypeInfo> TypeRegistry::find(TypeId id) const {
    std::shared_lock lock(m_mutex);
    if (id >= 1 && id <= m_types.size()) {
        return m_types[id - 1];
    }
    if (id >= kFirstUserTypeId && id - kFirstUserTypeId < m_user.size()) {
        return m_user[id - kFirstUserTypeId];
    }
    return std::nullopt;
}

std::optional<TypeInfo> TypeRegistry::find(std::string_view name) const {
    TypeId id = 0;
    {
        std::shared_lock lock(m_mutex);
        auto it = m_byName.find(std::string(name));
        if (it == m_byName.end()) {
            return std::nullopt;
        }
        id = it->second;
    }
    return find(id);
}

std::string TypeRegistry::nameOf(TypeId id) const {
    auto t = find(id);
    return t ? t->name : std::format("type#{}", id);
}

std::vector<TypeInfo> TypeRegistry::all() const {
    std::shared_lock lock(m_mutex);
    std::vector<TypeInfo> out = m_types;
    out.insert(out.end(), m_user.begin(), m_user.end());
    return out;
}

std::string TypeRegistry::typeNameOf(const Value& v) const {
    switch (v.type()) {
    case ValueType::Object:
        return nameOf(v.get_if<ObjectRef>()->type);
    case ValueType::Enum:
        return nameOf(v.get_if<EnumValue>()->type);
    case ValueType::Custom:
        return nameOf(v.custom()->type);
    default:
        return std::string(v.typeName());
    }
}

} // namespace semantoryta
