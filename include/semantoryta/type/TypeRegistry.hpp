#pragma once
// 타입 정보 · 등록 (Type 모듈). docs/API.md "Type".
//
// 기본 Value 타입은 TypeId = builtinTypeId(ValueType) (1 … 30). 등록 타입 (네이티브 클래스 · 열거형 · 사용자 값 타입) 은
// kFirstUserTypeId 부터. 이름은 런타임 안에서 유일하다 ("Vector3", "game.Item").
//
// 스레드 안전: 등록 (add*) 은 런타임 설정 단계에서 한 스레드가. 등록이 끝난 뒤 조회 (find*) 는 여러 스레드가 동시에 해도 된다
// (내부 shared_mutex).

#include <memory>
#include <optional>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <semantoryta/core/Error.hpp>
#include <semantoryta/value/Value.hpp>

namespace semantoryta {

inline constexpr TypeId kFirstUserTypeId = 1000;

[[nodiscard]] constexpr TypeId builtinTypeId(ValueType t) noexcept {
    return static_cast<TypeId>(t) + 1;
}

enum class TypeKind : u8 { Builtin, Class, Enum, ValueType };

struct EnumeratorInfo {
    std::string name;
    i64 value = 0;
    std::string doc;
};

struct TypeInfo {
    TypeId id = 0;
    TypeKind kind = TypeKind::Builtin;
    std::string name;   // "Vector3" · "game.ItemKind"
    std::string module; // 등록한 네이티브 모듈 (없으면 빈 문자열)
    std::string doc;
    std::vector<EnumeratorInfo> enumerators; // Enum 만
    ValueType builtin = ValueType::Null;     // Builtin 만
};

class TypeRegistry {
public:
    TypeRegistry();

    // 이름이 이미 있으면 AlreadyExists
    Result<TypeId> addClass(std::string name, std::string module = {}, std::string doc = {});
    Result<TypeId> addEnum(std::string name, std::vector<EnumeratorInfo> enumerators, std::string module = {},
                           std::string doc = {});
    Result<TypeId> addValueType(std::string name, std::string module = {}, std::string doc = {});

    [[nodiscard]] std::optional<TypeInfo> find(TypeId id) const;
    [[nodiscard]] std::optional<TypeInfo> find(std::string_view name) const;
    [[nodiscard]] std::string nameOf(TypeId id) const; // 없으면 "type#<id>"
    [[nodiscard]] std::vector<TypeInfo> all() const;   // id 순

    // Value 의 타입 이름 (Object · Enum · Custom 은 등록 이름)
    [[nodiscard]] std::string typeNameOf(const Value& v) const;

private:
    Result<TypeId> add(TypeInfo info);

    mutable std::shared_mutex m_mutex;
    std::vector<TypeInfo> m_types; // [id - 1] 는 기본, 등록 타입은 m_user
    std::vector<TypeInfo> m_user;  // [id - kFirstUserTypeId]
    std::unordered_map<std::string, TypeId> m_byName;
};

} // namespace semantoryta
