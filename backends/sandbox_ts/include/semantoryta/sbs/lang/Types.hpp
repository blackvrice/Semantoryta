#pragma once
// SandboxScript 타입. docs/19-SANDBOXSCRIPT.md 5장, ADR-0056 3.
//
// 타입은 TypeTable 에 한 번씩 만든다 (같은 모양 = 같은 TypeId — 배열 · 널 가능은 원소로 찾고, 구조체 · enum · 불투명은
// 선언마다 하나). Error 는 이미 보고한 오류의 자리 — 무엇과도 맞는다고 보고 같은 오류가 이어서 나지 않게 한다.

#include <string>
#include <string_view>
#include <vector>

#include "semantoryta/sbs/api/HostApi.hpp"

namespace semantoryta::sbs {

using TypeId = u32;

enum class TypeKind : u8 {
    Error,
    Void,
    Null,   // null 리터럴의 타입 (index 1 = undefined — v0.5 M8-T2, ADR-0085 5)
    Bool,   // TS boolean
    I32,    // SDK 의 i32 — 32 비트로 감싼다
    Number, // f64
    String,
    Array,     // T[] · Array<T> (elem)
    Nullable,  // T | null (elem) — index 1 = T | undefined (같은 표현, 서로 넣을 수 없다 — ADR-0085 5)
    Struct,    // interface · 객체 타입 (index → structs)
    Enum,      // enum (index → enums)
    Opaque,    // SDK 불투명 타입 (abi)
    Component, // ComponentRef<T> — defineComponent 의 const (elem = 값 구조체 T, index = Program::components 의 자리)
    Map,       // Map<K, V> (elem = K, index = V) — v0.5 M8-T4
    Set,       // Set<T> (elem = T)
    Coll,      // "sandbox" 컬렉션 (index = CollKind, elem = 원소 — 힙은 number, BitSet 은 boolean) — v0.5 M8-T5
};

struct TypeInfo {
    TypeKind kind = TypeKind::Error;
    TypeId elem = 0;
    u32 index = 0;
    api::AbiType abi = api::AbiType::Void;
};

struct StructField {
    std::string name;
    TypeId type = 0;
    bool readonly = false;
};
struct StructType {
    std::string name; // interface 이름, 익명이면 비어 있다 ("{ x: number }" 로 보인다)
    std::vector<StructField> fields;
    [[nodiscard]] const StructField* find(std::string_view n) const noexcept;
    [[nodiscard]] i32 indexOf(std::string_view n) const noexcept;
};
struct EnumMemberInfo {
    std::string name;
    i32 value = 0;
};
struct EnumType {
    std::string name;
    std::vector<EnumMemberInfo> members;
};

class TypeTable {
public:
    static constexpr TypeId kError = 0;
    static constexpr TypeId kVoid = 1;
    static constexpr TypeId kNull = 2;
    static constexpr TypeId kBool = 3;
    static constexpr TypeId kI32 = 4;
    static constexpr TypeId kNumber = 5;
    static constexpr TypeId kString = 6;
    static constexpr TypeId kUndefined = 7; // undefined 값 (Null 의 index 1)

    TypeTable();

    [[nodiscard]] TypeId arrayOf(TypeId elem);
    // T | null — T 가 이미 널 가능 · null 이면 그대로
    [[nodiscard]] TypeId nullableOf(TypeId elem);
    // T | undefined (Array.pop · Map.get … 의 결과) — T 가 이미 널 가능 · null 이면 그대로 (부르는 쪽이 섞임을 본다)
    [[nodiscard]] TypeId optionalOf(TypeId elem);
    // null · undefined 리터럴의 타입
    [[nodiscard]] bool isNullLiteral(TypeId t) const { return m_types[t].kind == TypeKind::Null; }
    // undefined 맛 (undefined 리터럴 · T | undefined)
    [[nodiscard]] bool isUndefinedFlavor(TypeId t) const {
        return (m_types[t].kind == TypeKind::Null || m_types[t].kind == TypeKind::Nullable) && m_types[t].index == 1;
    }
    [[nodiscard]] TypeId opaque(api::AbiType abi);
    // 구조체 · enum 은 선언마다 새 타입 (필드는 나중에 채울 수 있다 — 재귀 interface)
    TypeId newStruct(std::string name);
    TypeId newEnum(std::string name);
    // defineComponent 마다 하나 (v0.3 M3-T3)
    TypeId newComponentRef(TypeId data, u32 componentIndex);
    // Map<K, V> · Set<T> (v0.5 M8-T4) — 같은 인자 = 같은 TypeId
    [[nodiscard]] TypeId mapOf(TypeId key, TypeId value);
    [[nodiscard]] TypeId setOf(TypeId key);
    // "sandbox" 컬렉션 (v0.5 M8-T5) — kind = CollKind (script/vm/Intrinsics)
    [[nodiscard]] TypeId collOf(u32 kind, TypeId elem);
    // Map · Set 의 키가 될 수 있다 (i32 · number · string · boolean · enum — ADR-0085 4)
    [[nodiscard]] bool isKeyType(TypeId t) const;

    [[nodiscard]] const TypeInfo& info(TypeId t) const { return m_types[t]; }
    [[nodiscard]] TypeKind kind(TypeId t) const { return m_types[t].kind; }
    [[nodiscard]] StructType& structOf(TypeId t) { return m_structs[m_types[t].index]; }
    [[nodiscard]] const StructType& structOf(TypeId t) const { return m_structs[m_types[t].index]; }
    [[nodiscard]] EnumType& enumOf(TypeId t) { return m_enums[m_types[t].index]; }
    [[nodiscard]] const EnumType& enumOf(TypeId t) const { return m_enums[m_types[t].index]; }

    [[nodiscard]] bool isNumeric(TypeId t) const; // i32 · number · enum
    [[nodiscard]] bool isError(TypeId t) const { return t == kError; }
    // null 을 뺀 타입 (T | null → T)
    [[nodiscard]] TypeId nonNull(TypeId t) const;

    // src 값을 dst 자리에 넣을 수 있나 (상수 · 리터럴의 number → i32 는 부르는 쪽이 따로 본다).
    // i32 → number, enum → i32 · number, T · null → T | null. 배열 원소 · 구조체 필드는 양쪽으로 (참조 — 같은 실행
    // 배치)
    [[nodiscard]] bool assignable(TypeId src, TypeId dst) const;
    [[nodiscard]] std::string name(TypeId t) const;

private:
    bool assignableRec(TypeId src, TypeId dst, std::vector<std::pair<TypeId, TypeId>>& assumed) const;
    TypeId add(TypeInfo t);

    std::vector<TypeInfo> m_types;
    std::vector<StructType> m_structs;
    std::vector<EnumType> m_enums;
};

} // namespace semantoryta::sbs
