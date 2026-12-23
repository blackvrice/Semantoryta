#pragma once
// 언어 공통 값 (Value 모듈). docs/API.md "Value".
//
// 언어 사이 · 호스트와 스크립트 사이에서 주고받는 값은 모두 Value 다. 런타임 내부 객체 (Lua 테이블 · VM 참조) 는
// Value 로 복사하거나 검증된 핸들 (ObjectRef · FunctionRef · Handle) 로만 건넌다 — 다른 런타임에 직접 넘기지 않는다.
//
// - 정수 8 종 · 실수 2 종을 구분해 싣는다. 변환은 toInt64 · toDouble · as<T>() — 범위를 넘거나 정밀도를 잃으면
//   TypeError (조용히 자르지 않는다). 실수 → 정수는 정확히 정수일 때만.
// - String · Bytes · Array · Map 은 공유 불변 저장 (복사가 싸다). 고칠 때 mutableArray()/mutableMap() 이 필요하면
//   복사한다 (copy-on-write).
// - Map 은 넣은 차례를 지킨다 (결정적 순회). 키는 Value (보통 String · 정수).
// - 게임 · 그래픽 확장: Vector2/3/4 · Quaternion · Matrix4 · Transform · Color · EntityHandle · ResourceHandle.
//
// 스레드 안전: 값 타입. 같은 Value 를 여러 스레드가 동시에 읽을 수 있다 (공유 저장은 불변). 고치기는 한 스레드만.
//
//   Value v = Value::array({1, "two", 3.0});
//   auto n = v.at(0).toInt64();          // Result<i64> = 1
//   Value m = Value::map({{"hp", 100}, {"name", "orc"}});
//   m.get("hp")->as<i32>();               // Result<i32> = 100

#include <array>
#include <compare>
#include <initializer_list>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <semantoryta/core/Error.hpp>

namespace semantoryta {

// ★ 값은 직렬화 형식 · C ABI (semantoryta_value_type) 와 같다 — 끝에만 더한다.
enum class ValueType : u8 {
    Null = 0,
    Bool,
    Int8,
    Int16,
    Int32,
    Int64,
    UInt8,
    UInt16,
    UInt32,
    UInt64,
    Float32,
    Float64,
    String,
    Bytes,
    Array,
    Map,
    Object,   // 등록된 네이티브 클래스의 인스턴스 (ObjectRegistry 핸들)
    Function, // 스크립트 · 네이티브 함수 참조 (FunctionRef — 만든 컨텍스트 안에서만 유효)
    Handle,   // 일반 타입 핸들 (type · generation · id)
    Enum,     // 등록된 열거형 값
    Custom,   // 등록된 사용자 값 타입 (불변 공유)
    Vector2,
    Vector3,
    Vector4,
    Quaternion,
    Matrix4,
    Transform,
    Color,
    EntityHandle,
    ResourceHandle,
};
inline constexpr ValueType kLastValueType = ValueType::ResourceHandle;

[[nodiscard]] std::string_view valueTypeName(ValueType t) noexcept;

struct Vector2 {
    f32 x = 0, y = 0;
    bool operator==(const Vector2&) const = default;
};
struct Vector3 {
    f32 x = 0, y = 0, z = 0;
    bool operator==(const Vector3&) const = default;
};
struct Vector4 {
    f32 x = 0, y = 0, z = 0, w = 0;
    bool operator==(const Vector4&) const = default;
};
struct Quaternion {
    f32 x = 0, y = 0, z = 0, w = 1;
    bool operator==(const Quaternion&) const = default;
};
// 열 우선 (column-major) 4x4 — m[column * 4 + row]
struct Matrix4 {
    std::array<f32, 16> m{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    bool operator==(const Matrix4&) const = default;
};
struct Transform {
    Vector3 position;
    Quaternion rotation;
    Vector3 scale{1, 1, 1};
    bool operator==(const Transform&) const = default;
};
struct Color {
    f32 r = 0, g = 0, b = 0, a = 1;
    bool operator==(const Color&) const = default;
};

// 일반 핸들 — 0 = 없음. 세대 (generation) 가 다르면 무효 (지운 뒤 재사용된 칸)
struct Handle {
    u32 type = 0;
    u32 generation = 0;
    u64 id = 0;
    bool operator==(const Handle&) const = default;
};
struct EntityHandle {
    u64 id = 0;
    u32 generation = 0;
    u32 world = 0;
    bool operator==(const EntityHandle&) const = default;
};
struct ResourceHandle {
    u64 id = 0;
    u32 type = 0;
    u32 generation = 0;
    bool operator==(const ResourceHandle&) const = default;
};
// 네이티브 객체 참조 — ObjectRegistry 의 (칸 · 세대) 와 클래스 TypeId
struct ObjectRef {
    u64 id = 0;
    TypeId type = 0;
    bool operator==(const ObjectRef&) const = default;
};
// 함수 참조 — 함수가 사는 컨텍스트와 그 안의 번호. 다른 컨텍스트에서 부르면 Runtime 이 권한을 검사한다
struct FunctionRef {
    ContextId context = 0;
    u64 id = 0;
    bool operator==(const FunctionRef&) const = default;
};
struct EnumValue {
    TypeId type = 0;
    i64 value = 0;
    bool operator==(const EnumValue&) const = default;
};

class Value;

// 사용자 값 타입 — 불변 공유. 같음은 같은 타입 · 같은 바이트 (encoded) 로 본다
struct CustomValue {
    TypeId type = 0;
    std::shared_ptr<const void> data; // 호스트 C++ 객체 (선택 — 프로세스 밖으로 가지 않는다)
    std::vector<u8> encoded;          // 직렬화된 바이트 (직렬화 · 비교 · Worker 경계용)
    bool operator==(const CustomValue& o) const noexcept { return type == o.type && encoded == o.encoded; }
};

struct MapEntry;

class Value {
public:
    using Array = std::vector<Value>;
    using Map = std::vector<MapEntry>;

    Value() noexcept = default;
    Value(std::nullptr_t) noexcept {}
    Value(bool v) noexcept : m_data(v) {}
    Value(i8 v) noexcept : m_data(v) {}
    Value(i16 v) noexcept : m_data(v) {}
    Value(i32 v) noexcept : m_data(v) {}
    Value(i64 v) noexcept : m_data(v) {}
    Value(u8 v) noexcept : m_data(v) {}
    Value(u16 v) noexcept : m_data(v) {}
    Value(u32 v) noexcept : m_data(v) {}
    Value(u64 v) noexcept : m_data(v) {}
    // long / unsigned long 이 i32/i64 와 다른 타입인 플랫폼 (LP64 의 long long vs long) 을 위해
    template <class T>
        requires(std::is_integral_v<T> && !std::is_same_v<T, bool> && !std::is_same_v<T, char> &&
                 !std::is_same_v<T, i8> && !std::is_same_v<T, i16> && !std::is_same_v<T, i32> &&
                 !std::is_same_v<T, i64> && !std::is_same_v<T, u8> && !std::is_same_v<T, u16> &&
                 !std::is_same_v<T, u32> && !std::is_same_v<T, u64>)
    Value(T v) noexcept : Value(fromIntegral(v)) {}
    Value(f32 v) noexcept : m_data(v) {}
    Value(f64 v) noexcept : m_data(v) {}
    Value(const char* s) : m_data(std::make_shared<const std::string>(s)) {}
    Value(std::string_view s) : m_data(std::make_shared<const std::string>(s)) {}
    Value(std::string s) : m_data(std::make_shared<const std::string>(std::move(s))) {}
    Value(const Vector2& v) noexcept : m_data(v) {}
    Value(const Vector3& v) noexcept : m_data(v) {}
    Value(const Vector4& v) noexcept : m_data(v) {}
    Value(const Quaternion& v) noexcept : m_data(v) {}
    Value(const Matrix4& v) noexcept : m_data(v) {}
    Value(const Transform& v) noexcept : m_data(v) {}
    Value(const Color& v) noexcept : m_data(v) {}
    Value(const Handle& v) noexcept : m_data(v) {}
    Value(const EntityHandle& v) noexcept : m_data(v) {}
    Value(const ResourceHandle& v) noexcept : m_data(v) {}
    Value(const ObjectRef& v) noexcept : m_data(v) {}
    Value(const FunctionRef& v) noexcept : m_data(v) {}
    Value(const EnumValue& v) noexcept : m_data(v) {}
    Value(CustomValue v) : m_data(std::make_shared<const CustomValue>(std::move(v))) {}

    [[nodiscard]] static Value bytes(std::vector<u8> b);
    [[nodiscard]] static Value bytes(std::span<const u8> b);
    [[nodiscard]] static Value array(Array items = {});
    [[nodiscard]] static Value array(std::initializer_list<Value> items);
    // 기본 인자 (= {}) 로 두면 MapEntry 가 불완전한 시점에 vector<MapEntry> 가 인스턴스화된다 (libc++ · Clang 오류)
    [[nodiscard]] static Value map();
    [[nodiscard]] static Value map(Map entries);
    [[nodiscard]] static Value map(std::initializer_list<std::pair<Value, Value>> entries);

    [[nodiscard]] ValueType type() const noexcept { return static_cast<ValueType>(m_data.index()); }
    [[nodiscard]] std::string_view typeName() const noexcept { return valueTypeName(type()); }

    [[nodiscard]] bool isNull() const noexcept { return type() == ValueType::Null; }
    [[nodiscard]] bool isBool() const noexcept { return type() == ValueType::Bool; }
    [[nodiscard]] bool isInteger() const noexcept;
    [[nodiscard]] bool isFloat() const noexcept;
    [[nodiscard]] bool isNumber() const noexcept { return isInteger() || isFloat(); }
    [[nodiscard]] bool isString() const noexcept { return type() == ValueType::String; }
    [[nodiscard]] bool isArray() const noexcept { return type() == ValueType::Array; }
    [[nodiscard]] bool isMap() const noexcept { return type() == ValueType::Map; }

    // --- 검사 있는 변환 (실패 = TypeError, 메시지에 기대한 타입 · 실제 타입) ---
    [[nodiscard]] Result<bool> toBool() const;
    // 정수 · 정확히 정수인 실수 → i64. u64 > INT64_MAX · NaN · 소수부 · 범위 밖 = TypeError
    [[nodiscard]] Result<i64> toInt64() const;
    [[nodiscard]] Result<u64> toUInt64() const;
    // 숫자 → f64. |정수| > 2^53 은 정밀도를 잃으므로 TypeError
    [[nodiscard]] Result<f64> toDouble() const;
    [[nodiscard]] Result<std::string_view> toStringView() const; // String 만 (값이 살아 있는 동안 유효)
    // 사람이 읽는 표현 (디버그 · 로그). 모든 타입 — 실패하지 않는다
    [[nodiscard]] std::string toDisplayString() const;

    // 정수 · 실수 T 로 범위 검사 변환 (i8 … u64, f32, f64). f32 는 유한한 f64 를 반올림 (범위 밖 = TypeError)
    template <class T>
        requires(std::is_arithmetic_v<T> && !std::is_same_v<T, bool>)
    [[nodiscard]] Result<T> as() const;

    // --- 직접 접근 (타입이 다르면 nullptr) ---
    template <class T>
    [[nodiscard]] const T* get_if() const noexcept {
        return std::get_if<T>(&m_data);
    }
    [[nodiscard]] const std::string* string() const noexcept;
    [[nodiscard]] const std::vector<u8>* byteBuffer() const noexcept;
    [[nodiscard]] const Array* arrayItems() const noexcept;
    [[nodiscard]] const Map* mapEntries() const noexcept;
    [[nodiscard]] const CustomValue* custom() const noexcept;

    // 고치기 — 공유 중이면 복사한다 (copy-on-write). 타입이 다르면 nullptr
    [[nodiscard]] Array* mutableArray();
    [[nodiscard]] Map* mutableMap();

    // Array · Map 편의 — 범위 밖 · 없는 키 = Null
    [[nodiscard]] usize size() const noexcept; // Array · Map 항목 수, String · Bytes 바이트 수, 그 밖 0
    [[nodiscard]] const Value& at(usize index) const noexcept;
    [[nodiscard]] const Value* get(const Value& key) const noexcept; // Map 만, 없으면 nullptr
    [[nodiscard]] const Value* get(std::string_view key) const noexcept;
    [[nodiscard]] const Value* get(const char* key) const noexcept { return get(std::string_view(key)); }
    // Map 에 넣는다 (있으면 바꾼다). Map 이 아니면 InvalidState
    Result<> set(Value key, Value value);
    Result<> push(Value item); // Array 끝에

    // 깊은 같음 — 숫자는 타입까지 같아야 같다 (Int32(1) != Float64(1)). 수치 비교는 numericEquals
    friend bool operator==(const Value& a, const Value& b) noexcept;
    [[nodiscard]] bool numericEquals(const Value& o) const noexcept;

    // 깊이 · 항목 수 상한을 지키며 깊게 복사한다 (공유 저장을 끊는다 — 다른 스레드 · 컨텍스트로 넘길 때 선택)
    [[nodiscard]] Value deepCopy() const;

private:
    template <class T>
    static Value fromIntegral(T v) noexcept {
        if constexpr (std::is_signed_v<T>) {
            return Value(static_cast<i64>(v));
        } else {
            return Value(static_cast<u64>(v));
        }
    }

    // ★ 순서 = ValueType 값
    using Storage = std::variant<std::monostate, bool, i8, i16, i32, i64, u8, u16, u32, u64, f32, f64,
                                 std::shared_ptr<const std::string>, std::shared_ptr<const std::vector<u8>>,
                                 std::shared_ptr<Array>, std::shared_ptr<Map>, ObjectRef, FunctionRef, Handle,
                                 EnumValue, std::shared_ptr<const CustomValue>, Vector2, Vector3, Vector4, Quaternion,
                                 Matrix4, Transform, Color, EntityHandle, ResourceHandle>;
    Storage m_data;
};

struct MapEntry {
    Value key;
    Value value;
    friend bool operator==(const MapEntry&, const MapEntry&) = default;
};

[[nodiscard]] Error typeMismatch(ValueType expected, const Value& actual, std::string_view what = {});
[[nodiscard]] Error typeMismatch(std::string_view expected, const Value& actual, std::string_view what = {});

namespace detail {
[[nodiscard]] Result<i64> valueToInt64(const Value& v);
[[nodiscard]] Result<u64> valueToUInt64(const Value& v);
[[nodiscard]] Result<f64> valueToDouble(const Value& v);
[[nodiscard]] Error numericRange(std::string_view target, const Value& v);
} // namespace detail

template <class T>
    requires(std::is_arithmetic_v<T> && !std::is_same_v<T, bool>)
Result<T> Value::as() const {
    if constexpr (std::is_floating_point_v<T>) {
        auto d = detail::valueToDouble(*this);
        if (!d) {
            return std::unexpected(d.error());
        }
        if constexpr (std::is_same_v<T, f32>) {
            const f64 x = *d;
            if (x == x && (x > 3.4028234663852886e38 || x < -3.4028234663852886e38)) {
                return std::unexpected(detail::numericRange("Float32", *this));
            }
        }
        return static_cast<T>(*d);
    } else if constexpr (std::is_signed_v<T>) {
        auto i = detail::valueToInt64(*this);
        if (!i) {
            return std::unexpected(i.error());
        }
        if (*i < static_cast<i64>(std::numeric_limits<T>::min()) ||
            *i > static_cast<i64>(std::numeric_limits<T>::max())) {
            return std::unexpected(detail::numericRange(sizeof(T) == 1   ? "Int8"
                                                        : sizeof(T) == 2 ? "Int16"
                                                        : sizeof(T) == 4 ? "Int32"
                                                                         : "Int64",
                                                        *this));
        }
        return static_cast<T>(*i);
    } else {
        auto u = detail::valueToUInt64(*this);
        if (!u) {
            return std::unexpected(u.error());
        }
        if (*u > static_cast<u64>(std::numeric_limits<T>::max())) {
            return std::unexpected(detail::numericRange(sizeof(T) == 1   ? "UInt8"
                                                        : sizeof(T) == 2 ? "UInt16"
                                                        : sizeof(T) == 4 ? "UInt32"
                                                                         : "UInt64",
                                                        *this));
        }
        return static_cast<T>(*u);
    }
}

} // namespace semantoryta
