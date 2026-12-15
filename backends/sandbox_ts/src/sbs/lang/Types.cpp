#include "semantoryta/sbs/lang/Types.hpp"

#include <algorithm>

namespace semantoryta::sbs {

const StructField* StructType::find(std::string_view n) const noexcept {
    for (const StructField& f : fields) {
        if (f.name == n) {
            return &f;
        }
    }
    return nullptr;
}

i32 StructType::indexOf(std::string_view n) const noexcept {
    for (usize i = 0; i < fields.size(); ++i) {
        if (fields[i].name == n) {
            return static_cast<i32>(i);
        }
    }
    return -1;
}

TypeTable::TypeTable() {
    // kError … kString 의 순서 그대로
    for (const TypeKind k : {TypeKind::Error, TypeKind::Void, TypeKind::Null, TypeKind::Bool, TypeKind::I32,
                             TypeKind::Number, TypeKind::String}) {
        TypeInfo t;
        t.kind = k;
        m_types.push_back(t);
    }
    TypeInfo undef; // kUndefined
    undef.kind = TypeKind::Null;
    undef.index = 1;
    m_types.push_back(undef);
}

TypeId TypeTable::add(TypeInfo t) {
    m_types.push_back(t);
    return static_cast<TypeId>(m_types.size() - 1);
}

TypeId TypeTable::arrayOf(TypeId elem) {
    if (elem == kError) {
        return kError;
    }
    for (usize i = 0; i < m_types.size(); ++i) {
        if (m_types[i].kind == TypeKind::Array && m_types[i].elem == elem) {
            return static_cast<TypeId>(i);
        }
    }
    TypeInfo t;
    t.kind = TypeKind::Array;
    t.elem = elem;
    return add(t);
}

namespace {
TypeId findOrAddNullable(std::vector<TypeInfo>& types, TypeId elem, u32 flavor) {
    for (usize i = 0; i < types.size(); ++i) {
        if (types[i].kind == TypeKind::Nullable && types[i].elem == elem && types[i].index == flavor) {
            return static_cast<TypeId>(i);
        }
    }
    TypeInfo t;
    t.kind = TypeKind::Nullable;
    t.elem = elem;
    t.index = flavor;
    types.push_back(t);
    return static_cast<TypeId>(types.size() - 1);
}
} // namespace

TypeId TypeTable::nullableOf(TypeId elem) {
    if (elem == kError || kind(elem) == TypeKind::Null || kind(elem) == TypeKind::Nullable) {
        return elem;
    }
    return findOrAddNullable(m_types, elem, 0);
}

TypeId TypeTable::optionalOf(TypeId elem) {
    if (elem == kError || kind(elem) == TypeKind::Null || kind(elem) == TypeKind::Nullable) {
        return elem;
    }
    return findOrAddNullable(m_types, elem, 1);
}

TypeId TypeTable::opaque(api::AbiType abi) {
    for (usize i = 0; i < m_types.size(); ++i) {
        if (m_types[i].kind == TypeKind::Opaque && m_types[i].abi == abi) {
            return static_cast<TypeId>(i);
        }
    }
    TypeInfo t;
    t.kind = TypeKind::Opaque;
    t.abi = abi;
    return add(t);
}

TypeId TypeTable::newStruct(std::string n) {
    m_structs.push_back(StructType{std::move(n), {}});
    TypeInfo t;
    t.kind = TypeKind::Struct;
    t.index = static_cast<u32>(m_structs.size() - 1);
    return add(t);
}

TypeId TypeTable::newEnum(std::string n) {
    m_enums.push_back(EnumType{std::move(n), {}});
    TypeInfo t;
    t.kind = TypeKind::Enum;
    t.index = static_cast<u32>(m_enums.size() - 1);
    return add(t);
}

TypeId TypeTable::newComponentRef(TypeId data, u32 componentIndex) {
    TypeInfo t;
    t.kind = TypeKind::Component;
    t.elem = data;
    t.index = componentIndex;
    return add(t);
}

TypeId TypeTable::mapOf(TypeId key, TypeId value) {
    if (key == kError || value == kError) {
        return kError;
    }
    for (usize i = 0; i < m_types.size(); ++i) {
        if (m_types[i].kind == TypeKind::Map && m_types[i].elem == key && m_types[i].index == value) {
            return static_cast<TypeId>(i);
        }
    }
    TypeInfo t;
    t.kind = TypeKind::Map;
    t.elem = key;
    t.index = value;
    return add(t);
}

TypeId TypeTable::setOf(TypeId key) {
    if (key == kError) {
        return kError;
    }
    for (usize i = 0; i < m_types.size(); ++i) {
        if (m_types[i].kind == TypeKind::Set && m_types[i].elem == key) {
            return static_cast<TypeId>(i);
        }
    }
    TypeInfo t;
    t.kind = TypeKind::Set;
    t.elem = key;
    return add(t);
}

TypeId TypeTable::collOf(u32 collKind, TypeId elem) {
    if (elem == kError) {
        return kError;
    }
    for (usize i = 0; i < m_types.size(); ++i) {
        if (m_types[i].kind == TypeKind::Coll && m_types[i].index == collKind && m_types[i].elem == elem) {
            return static_cast<TypeId>(i);
        }
    }
    TypeInfo t;
    t.kind = TypeKind::Coll;
    t.index = collKind;
    t.elem = elem;
    return add(t);
}

bool TypeTable::isKeyType(TypeId t) const {
    const TypeKind k = kind(t);
    return k == TypeKind::I32 || k == TypeKind::Number || k == TypeKind::String || k == TypeKind::Bool ||
           k == TypeKind::Enum || k == TypeKind::Error;
}

bool TypeTable::isNumeric(TypeId t) const {
    const TypeKind k = kind(t);
    return k == TypeKind::I32 || k == TypeKind::Number || k == TypeKind::Enum;
}

TypeId TypeTable::nonNull(TypeId t) const {
    return kind(t) == TypeKind::Nullable ? m_types[t].elem : t;
}

bool TypeTable::assignable(TypeId src, TypeId dst) const {
    std::vector<std::pair<TypeId, TypeId>> assumed;
    return assignableRec(src, dst, assumed);
}

bool TypeTable::assignableRec(TypeId src, TypeId dst, std::vector<std::pair<TypeId, TypeId>>& assumed) const {
    if (src == dst || src == kError || dst == kError) {
        return true;
    }
    const TypeKind sk = kind(src);
    const TypeKind dk = kind(dst);
    if (dk == TypeKind::Nullable) {
        // null 과 undefined 는 맛이 같아야 한다 (T | null 자리에 undefined 를 넣을 수 없다 — tsc 와 같다)
        const bool sameFlavor = m_types[src].index == m_types[dst].index;
        return (sk == TypeKind::Null && sameFlavor) ||
               (sk != TypeKind::Null && sk != TypeKind::Nullable && assignableRec(src, m_types[dst].elem, assumed)) ||
               (sk == TypeKind::Nullable && sameFlavor && assignableRec(m_types[src].elem, m_types[dst].elem, assumed));
    }
    if (dk == TypeKind::Number) {
        return sk == TypeKind::I32 || sk == TypeKind::Enum;
    }
    if (dk == TypeKind::I32) {
        return sk == TypeKind::Enum;
    }
    if (sk == TypeKind::Array && dk == TypeKind::Array) {
        // 배열은 참조라 원소 타입이 같아야 한다 (i32[] 를 number[] 자리에 넣으면 거기서 1.5 를 넣을 수 있다)
        return m_types[src].elem == m_types[dst].elem ||
               (assignableRec(m_types[src].elem, m_types[dst].elem, assumed) &&
                assignableRec(m_types[dst].elem, m_types[src].elem, assumed));
    }
    if (sk == TypeKind::Struct && dk == TypeKind::Struct) {
        // 재귀 구조체: 지금 비교 중인 짝은 맞다고 가정한다
        if (std::find(assumed.begin(), assumed.end(), std::pair{src, dst}) != assumed.end()) {
            return true;
        }
        assumed.emplace_back(src, dst);
        const StructType& s = structOf(src);
        const StructType& d = structOf(dst);
        if (s.fields.size() != d.fields.size()) {
            return false;
        }
        for (const StructField& df : d.fields) {
            const StructField* sf = s.find(df.name);
            if (sf == nullptr) {
                return false;
            }
            // 필드는 양쪽으로 — 같은 객체를 두 타입으로 본다 (참조). readonly 필드도: 실행 표현 (i32 · f64 칸) 이
            // 같아야 한다 (ADR-0058 — 구조체 배치는 필드 이름 순, 같은 필드 집합 + 같은 필드 타입 = 같은 배치)
            if (!assignableRec(sf->type, df.type, assumed) || !assignableRec(df.type, sf->type, assumed)) {
                return false;
            }
        }
        return true;
    }
    return false;
}

std::string TypeTable::name(TypeId t) const {
    const TypeInfo& i = m_types[t];
    switch (i.kind) {
    case TypeKind::Error:
        return "(오류)";
    case TypeKind::Void:
        return "void";
    case TypeKind::Null:
        return i.index == 1 ? "undefined" : "null";
    case TypeKind::Bool:
        return "boolean";
    case TypeKind::I32:
        return "i32";
    case TypeKind::Number:
        return "number";
    case TypeKind::String:
        return "string";
    case TypeKind::Array: {
        const TypeKind ek = kind(i.elem);
        const std::string e = name(i.elem);
        return ek == TypeKind::Nullable ? "(" + e + ")[]" : e + "[]";
    }
    case TypeKind::Nullable:
        return name(i.elem) + (i.index == 1 ? " | undefined" : " | null");
    case TypeKind::Struct: {
        const StructType& s = m_structs[i.index];
        if (!s.name.empty()) {
            return s.name;
        }
        std::string out = "{ ";
        for (usize k = 0; k < s.fields.size(); ++k) {
            if (k > 0) {
                out += "; ";
            }
            out += s.fields[k].name + ": " + name(s.fields[k].type);
        }
        return out + " }";
    }
    case TypeKind::Enum:
        return m_enums[i.index].name;
    case TypeKind::Opaque:
        return std::string(api::abiTypeName(i.abi));
    case TypeKind::Component:
        return "ComponentRef<" + name(i.elem) + ">";
    case TypeKind::Map:
        return "Map<" + name(i.elem) + ", " + name(i.index) + ">";
    case TypeKind::Set:
        return "Set<" + name(i.elem) + ">";
    case TypeKind::Coll: {
        static constexpr const char* kNames[] = {"?",       "Stack",   "Queue",  "Deque", "PriorityQueue",
                                                 "MinHeap", "MaxHeap", "BitSet", "Graph"};
        const std::string base = i.index < std::size(kNames) ? kNames[i.index] : "?";
        return i.index >= 5 ? base : base + "<" + name(i.elem) + ">";
    }
    }
    return "?";
}

} // namespace semantoryta::sbs
