#pragma once
// 네이티브 API 바인딩 (Binding 모듈). docs/API.md "Binding", docs/BINDING.md.
//
// C++ 함수 · 클래스 · 열거형 · 상수를 한 번 등록하면 모든 언어 백엔드가 같은 정의를 쓴다 (공통 Binding Metadata).
// 등록 정보는 Reflection (FunctionInfo · ParamInfo) 이기도 하다 — 선언 파일 · 문서 생성기 (reflection/Generators.hpp)
// 가 읽는다.
//
//   runtime.bindings().module("math")
//       .function("add", [](f32 a, f32 b) { return a + b; }, {.params = {"a", "b"}, .doc = "a + b"})
//       .function("clamp", clampValue, {.params = {"x", "lo", "hi"}, .defaults = {Value(0.0), Value(1.0)}});
//
//   runtime.bindings().registerClass<Vec3>("Vec3")
//       .constructor<f32, f32, f32>({.params = {"x", "y", "z"}})
//       .property("x", &Vec3::x)
//       .method("length", &Vec3::length);
//
// 검사 (호출마다 — 우회할 수 없다: 백엔드는 IHostBridge::callNative 로만 부른다):
//   - 인자 수 · 타입 (Value → C++ 변환, 정수 범위 · 정밀도 포함). 오류 메시지에 함수 · 인자 이름 · 기대 · 실제 타입.
//   - 권한 (FunctionInfo::permission) — Runtime 이 CallContext::permissions 로 검사.
//   - 스레드 (ThreadAffinity::OwnerThread — 런타임을 만든 스레드에서만).
//   - 객체 수명 — 객체 인자는 ObjectRegistry 핸들 (세대 · 타입) 로 찾는다. 지운 객체는 InvalidHandle.
//   - C++ 예외는 NativeBindingError 로 바뀐다 (백엔드 · C ABI 밖으로 나가지 않는다).
//
// 스레드 안전: 등록은 설정 단계에서 한 스레드가 (컨텍스트를 만들면 동결된다 — freeze). 동결 뒤 조회 · 호출은 동시에 해도 된다.

#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <type_traits>
#include <typeindex>
#include <unordered_map>
#include <utility>
#include <vector>

#include <semantoryta/binding/ObjectRegistry.hpp>
#include <semantoryta/core/Error.hpp>
#include <semantoryta/permission/Permission.hpp>
#include <semantoryta/resource/ResourceLimits.hpp>
#include <semantoryta/type/TypeRegistry.hpp>
#include <semantoryta/value/Value.hpp>

namespace semantoryta {

class BindingRegistry;

enum class ThreadAffinity : u8 {
    Any,         // 어느 스레드에서나 (함수가 스스로 스레드 안전)
    OwnerThread, // 런타임을 만든 스레드에서만 (UI · 그래픽 API)
};

// 네이티브 함수가 받는 호출 정보
struct CallContext {
    ContextId context = 0;
    std::string_view contextName;
    TrustLevel trust = TrustLevel::Trusted;
    const PermissionSet* permissions = nullptr; // 유효 권한 (다른 컨텍스트 호출이면 교집합)
    const ResourceLimits* limits = nullptr;
    ObjectRegistry* objects = nullptr;
    const BindingRegistry* bindings = nullptr;
    ResourceTracker* resources = nullptr;
    std::thread::id ownerThread{};
    std::string_view function; // 지금 부르는 함수의 정규 이름 ("math.add")
    void* host = nullptr;      // Runtime 내부 (확장용)
};

struct ParamInfo {
    std::string name;
    std::string type; // 정규 타입 이름 ("Float32", "Array<String>", "Optional<Int32>", "Object<Vec3>", "Any")
    bool optional = false;
    std::optional<Value> defaultValue;
    std::string doc;
};

struct FunctionInfo {
    std::string name;      // "add"
    std::string qualified; // "math.add" · "Vec3.length"
    std::vector<ParamInfo> params;
    std::string returnType = "Null";
    bool variadic = false; // 끝 인자 수 제한 없음 (raw)
    std::string doc;
    bool deprecated = false;
    std::string deprecationMessage;
    std::string permission; // 비면 권한 불필요
    ThreadAffinity thread = ThreadAffinity::Any;
    std::string since;      // API 버전 ("0.1")
    bool isMethod = false;  // 첫 인자가 self (클래스 메서드 · 속성)
};

using NativeCallback = std::function<Result<Value>(CallContext&, std::span<const Value>)>;

struct NativeOverload {
    FunctionInfo info;
    NativeCallback callback;
    // 인자가 이 오버로드에 맞는가 (변환이 성공하는가) — 오버로드가 여럿일 때 고르기에 쓴다. 비면 수만 본다
    std::function<bool(CallContext&, std::span<const Value>)> accepts;
    u32 minArgs = 0;
    u32 maxArgs = 0; // kVariadic = 제한 없음
};
inline constexpr u32 kVariadic = 0xFFFFFFFFu;

class NativeFunction {
public:
    std::string name;
    std::string module;     // "" = 전역
    std::string qualified;  // "math.add"
    std::vector<NativeOverload> overloads;

    // 오버로드 고르기 · 기본값 채우기 · 예외 잡기. 권한 · 스레드 검사는 Runtime (IHostBridge::callNative) 이 먼저 한다
    [[nodiscard]] Result<Value> call(CallContext& ctx, std::span<const Value> args) const;
    [[nodiscard]] const FunctionInfo& info() const { return overloads.front().info; }
    // 모든 오버로드의 권한 (보통 하나)
    [[nodiscard]] std::vector<std::string> requiredPermissions() const;
};

struct PropertyBinding {
    std::string name;
    std::string type;
    std::string doc;
    NativeFunction getter;
    std::optional<NativeFunction> setter; // 없으면 읽기 전용
};

struct ConstantBinding {
    std::string name;
    Value value;
    std::string doc;
};

struct ClassBinding {
    std::string name;  // "Vec3"
    std::string module;
    TypeId type = 0;
    std::type_index cppType = typeid(void);
    std::string doc;
    std::optional<NativeFunction> constructor;
    std::vector<NativeFunction> methods;       // self 가 첫 인자
    std::vector<NativeFunction> staticMethods;
    std::vector<PropertyBinding> properties;
    std::function<void(void*)> finalizer;      // 객체가 지워질 때 (destructor 전 — 선택)

    [[nodiscard]] const NativeFunction* findMethod(std::string_view n) const;
    [[nodiscard]] const NativeFunction* findStatic(std::string_view n) const;
    [[nodiscard]] const PropertyBinding* findProperty(std::string_view n) const;
};

struct NativeModule {
    std::string name; // "" = 전역 (registerClass 의 기본)
    std::string doc;
    std::string version = "0.1";
    std::string permission; // import 에 필요한 권한 (비면 허락 목록만 본다)
    std::vector<NativeFunction> functions;
    std::vector<ConstantBinding> constants;
    std::vector<TypeId> classes; // ClassBinding 은 BindingRegistry 에
    std::vector<TypeId> enums;

    [[nodiscard]] const NativeFunction* findFunction(std::string_view n) const;
};

struct FunctionOptions {
    std::vector<std::string> params{};  // 인자 이름 (없으면 arg1, arg2, …)
    std::vector<Value> defaults{};      // 끝 인자들의 기본값 (뒤에서부터 채운다)
    std::string doc{};
    std::string permission{};
    bool deprecated = false;
    std::string deprecationMessage{};
    ThreadAffinity thread = ThreadAffinity::Any;
    std::string since{};
    std::vector<std::string> paramDocs{};
};

// ---------------------------------------------------------------------------------------------------------------
// 값 변환 — ValueTraits<T> 특수화가 있는 타입은 값으로 건넌다. 없는 클래스 타입은 등록된 네이티브 객체로 본다.
// ---------------------------------------------------------------------------------------------------------------

template <class T>
struct ValueTraits; // 특수화: kValueLike, fromValue, toValue, typeName

template <class T>
concept ValueLike = requires { ValueTraits<T>::kValueLike; };

template <>
struct ValueTraits<Value> {
    static constexpr bool kValueLike = true;
    static Result<Value> fromValue(const Value& v, CallContext&) { return v; }
    static Result<Value> toValue(const Value& v, CallContext&) { return v; }
    static std::string typeName(const BindingRegistry*) { return "Any"; }
};

template <>
struct ValueTraits<bool> {
    static constexpr bool kValueLike = true;
    static Result<bool> fromValue(const Value& v, CallContext&) { return v.toBool(); }
    static Result<Value> toValue(bool b, CallContext&) { return Value(b); }
    static std::string typeName(const BindingRegistry*) { return "Bool"; }
};

template <class T>
    requires(std::is_arithmetic_v<T> && !std::is_same_v<T, bool> && !std::is_same_v<T, char>)
struct ValueTraits<T> {
    static constexpr bool kValueLike = true;
    static Result<T> fromValue(const Value& v, CallContext&) { return v.as<T>(); }
    static Result<Value> toValue(T x, CallContext&) { return Value(x); }
    static std::string typeName(const BindingRegistry*) {
        if constexpr (std::is_floating_point_v<T>) {
            return sizeof(T) == 4 ? "Float32" : "Float64";
        } else if constexpr (std::is_signed_v<T>) {
            return sizeof(T) == 1 ? "Int8" : sizeof(T) == 2 ? "Int16" : sizeof(T) == 4 ? "Int32" : "Int64";
        } else {
            return sizeof(T) == 1 ? "UInt8" : sizeof(T) == 2 ? "UInt16" : sizeof(T) == 4 ? "UInt32" : "UInt64";
        }
    }
};

namespace detail {
[[nodiscard]] Result<> checkStringLimit(const std::string& s, CallContext& c);
[[nodiscard]] Result<> checkArrayLimit(usize n, CallContext& c);
} // namespace detail

template <>
struct ValueTraits<std::string> {
    static constexpr bool kValueLike = true;
    static Result<std::string> fromValue(const Value& v, CallContext&) {
        auto s = v.toStringView();
        if (!s) {
            return std::unexpected(s.error());
        }
        return std::string(*s);
    }
    static Result<Value> toValue(const std::string& s, CallContext& c) {
        if (auto r = detail::checkStringLimit(s, c); !r) {
            return std::unexpected(r.error());
        }
        return Value(s);
    }
    static std::string typeName(const BindingRegistry*) { return "String"; }
};

// 인자 전용 — 호출 동안만 유효 (돌려주기는 std::string 으로)
template <>
struct ValueTraits<std::string_view> {
    static constexpr bool kValueLike = true;
    static Result<std::string_view> fromValue(const Value& v, CallContext&) { return v.toStringView(); }
    static Result<Value> toValue(std::string_view s, CallContext& c) {
        return ValueTraits<std::string>::toValue(std::string(s), c);
    }
    static std::string typeName(const BindingRegistry*) { return "String"; }
};

template <class T>
    requires ValueLike<T>
struct ValueTraits<std::vector<T>> {
    static constexpr bool kValueLike = true;
    static Result<std::vector<T>> fromValue(const Value& v, CallContext& c) {
        const Value::Array* a = v.arrayItems();
        if (a == nullptr) {
            return std::unexpected(typeMismatch(typeName(c.bindings), v));
        }
        std::vector<T> out;
        out.reserve(a->size());
        for (usize i = 0; i < a->size(); ++i) {
            auto x = ValueTraits<T>::fromValue((*a)[i], c);
            if (!x) {
                Error e = x.error();
                e.message = "[" + std::to_string(i) + "]: " + e.message;
                return std::unexpected(std::move(e));
            }
            out.push_back(std::move(*x));
        }
        return out;
    }
    static Result<Value> toValue(const std::vector<T>& xs, CallContext& c) {
        if (auto r = detail::checkArrayLimit(xs.size(), c); !r) {
            return std::unexpected(r.error());
        }
        Value::Array out;
        out.reserve(xs.size());
        for (const T& x : xs) {
            auto v = ValueTraits<T>::toValue(x, c);
            if (!v) {
                return v;
            }
            out.push_back(std::move(*v));
        }
        return Value::array(std::move(out));
    }
    static std::string typeName(const BindingRegistry* r) { return "Array<" + ValueTraits<T>::typeName(r) + ">"; }
};

template <class T>
    requires ValueLike<T>
struct ValueTraits<std::optional<T>> {
    static constexpr bool kValueLike = true;
    static Result<std::optional<T>> fromValue(const Value& v, CallContext& c) {
        if (v.isNull()) {
            return std::optional<T>{};
        }
        auto x = ValueTraits<T>::fromValue(v, c);
        if (!x) {
            return std::unexpected(x.error());
        }
        return std::optional<T>(std::move(*x));
    }
    static Result<Value> toValue(const std::optional<T>& x, CallContext& c) {
        if (!x) {
            return Value();
        }
        return ValueTraits<T>::toValue(*x, c);
    }
    static std::string typeName(const BindingRegistry* r) { return "Optional<" + ValueTraits<T>::typeName(r) + ">"; }
};

namespace detail {
// Map {x=…, y=…} · Array [x, y] 를 수학 타입으로 (Lua · JS 같은 언어가 테이블 · 객체로 건넬 때)
[[nodiscard]] Result<f32> mathComponent(const Value& v, std::string_view field, usize index, std::string_view type);
} // namespace detail

#define SEMANTORYTA_PLAIN_VALUE_TRAITS(T, NAME)                                                                          \
    template <>                                                                                                        \
    struct ValueTraits<T> {                                                                                            \
        static constexpr bool kValueLike = true;                                                                       \
        static Result<T> fromValue(const Value& v, CallContext&);                                                      \
        static Result<Value> toValue(const T& x, CallContext&) { return Value(x); }                                    \
        static std::string typeName(const BindingRegistry*) { return NAME; }                                           \
    };

SEMANTORYTA_PLAIN_VALUE_TRAITS(Vector2, "Vector2")
SEMANTORYTA_PLAIN_VALUE_TRAITS(Vector3, "Vector3")
SEMANTORYTA_PLAIN_VALUE_TRAITS(Vector4, "Vector4")
SEMANTORYTA_PLAIN_VALUE_TRAITS(Quaternion, "Quaternion")
SEMANTORYTA_PLAIN_VALUE_TRAITS(Color, "Color")
SEMANTORYTA_PLAIN_VALUE_TRAITS(Matrix4, "Matrix4")
SEMANTORYTA_PLAIN_VALUE_TRAITS(Transform, "Transform")
SEMANTORYTA_PLAIN_VALUE_TRAITS(Handle, "Handle")
SEMANTORYTA_PLAIN_VALUE_TRAITS(EntityHandle, "EntityHandle")
SEMANTORYTA_PLAIN_VALUE_TRAITS(ResourceHandle, "ResourceHandle")
SEMANTORYTA_PLAIN_VALUE_TRAITS(ObjectRef, "Object")
SEMANTORYTA_PLAIN_VALUE_TRAITS(FunctionRef, "Function")
#undef SEMANTORYTA_PLAIN_VALUE_TRAITS

// 열거형 변환 (BindingRegistry 정의 뒤에 정의 — MSVC 는 제약된 부분 특수화의 멤버를 밖에서 정의하지 못한다)
template <class E>
Result<E> enumFromValue(const Value& v, CallContext& c);
template <class E>
Result<Value> enumToValue(E e, CallContext& c);
template <class E>
std::string enumTypeName(const BindingRegistry* r);

// 열거형 — 등록된 열거형이면 EnumValue, 아니면 Int64. 받을 때는 같은 타입의 EnumValue 또는 정수
template <class E>
    requires std::is_enum_v<E>
struct ValueTraits<E> {
    static constexpr bool kValueLike = true;
    static Result<E> fromValue(const Value& v, CallContext& c) { return enumFromValue<E>(v, c); }
    static Result<Value> toValue(E e, CallContext& c) { return enumToValue<E>(e, c); }
    static std::string typeName(const BindingRegistry* r) { return enumTypeName<E>(r); }
};

// ---------------------------------------------------------------------------------------------------------------
// BindingRegistry
// ---------------------------------------------------------------------------------------------------------------

template <class T>
class ClassBuilder;
class ModuleBuilder;

class BindingRegistry {
public:
    explicit BindingRegistry(TypeRegistry& types);
    BindingRegistry(const BindingRegistry&) = delete;
    BindingRegistry& operator=(const BindingRegistry&) = delete;

    // 모듈 (없으면 만든다). "" = 전역
    ModuleBuilder module(std::string name);
    template <class T>
    ClassBuilder<T> registerClass(std::string name, std::string module = {});
    template <class E>
    TypeId registerEnum(std::string name, std::initializer_list<std::pair<std::string_view, E>> values,
                        std::string module = {}, std::string doc = {});

    [[nodiscard]] const NativeModule* findModule(std::string_view name) const;
    [[nodiscard]] std::vector<const NativeModule*> modules() const; // 이름 순
    [[nodiscard]] const ClassBinding* findClass(TypeId id) const;
    [[nodiscard]] const ClassBinding* findClass(std::string_view name) const;
    [[nodiscard]] TypeId classIdOf(std::type_index t) const;
    template <class T>
    [[nodiscard]] TypeId classId() const {
        return classIdOf(std::type_index(typeid(T)));
    }
    [[nodiscard]] TypeId enumIdOf(std::type_index t) const;
    [[nodiscard]] TypeRegistry& types() const noexcept { return m_types; }

    // 등록 중 생긴 오류 (중복 이름 · 동결 뒤 등록) — 컨텍스트를 만들 때 Runtime 이 검사한다
    [[nodiscard]] Result<> validate() const;
    void freeze() noexcept { m_frozen = true; }
    [[nodiscard]] bool frozen() const noexcept { return m_frozen; }

    // 내부 (빌더용)
    NativeModule* moduleForBuild(const std::string& name);
    ClassBinding* addClass(std::string name, std::string module, std::type_index cppType);
    TypeId addEnum(std::string name, std::vector<EnumeratorInfo> values, std::string module, std::string doc,
                   std::type_index cppType);
    void recordError(std::string message);
    NativeFunction& addFunction(NativeModule& m, std::string name);
    // 함수 · 메서드에 오버로드 하나를 더한다 (같은 이름이면 오버로드)
    static void addOverload(NativeFunction& fn, NativeOverload ov);

private:
    TypeRegistry& m_types;
    std::deque<NativeModule> m_modules;    // 주소가 안 바뀐다
    std::deque<ClassBinding> m_classes;
    std::unordered_map<std::type_index, TypeId> m_classByCpp;
    std::unordered_map<std::type_index, TypeId> m_enumByCpp;
    std::vector<std::string> m_errors;
    bool m_frozen = false;
};

// ---------------------------------------------------------------------------------------------------------------
// 함수 감싸기 (템플릿)
// ---------------------------------------------------------------------------------------------------------------

namespace detail {

template <class T>
struct IsSharedPtr : std::false_type {};
template <class T>
struct IsSharedPtr<std::shared_ptr<T>> : std::true_type {
    using Element = T;
};

template <class T>
struct IsResult : std::false_type {};
template <class T>
struct IsResult<std::expected<T, Error>> : std::true_type {
    using ValueT = T;
};

template <class T>
struct IsValueSpan : std::false_type {};
template <class T>
    requires ValueLike<T>
struct IsValueSpan<std::span<const T>> : std::true_type {
    using Element = T;
};

template <class>
inline constexpr bool kAlwaysFalse = false;

[[nodiscard]] Error argumentError(const Error& inner, std::string_view function, usize index, std::string_view name);
[[nodiscard]] std::unexpected<Error> notRegistered(std::string_view what);

// 객체 인자: 핸들 → T 의 shared_ptr (타입 · 세대 검사)
template <class T>
Result<std::shared_ptr<T>> objectArg(const Value& v, CallContext& c) {
    using U = std::remove_cv_t<T>;
    if (c.bindings == nullptr || c.objects == nullptr) {
        return std::unexpected(Error{ErrorCode::InternalError, "binding call without registry", {}, {}, {}});
    }
    const TypeId id = c.bindings->classId<U>();
    if (id == 0) {
        return notRegistered(typeid(U).name());
    }
    const ObjectRef* ref = v.get_if<ObjectRef>();
    if (ref == nullptr) {
        return std::unexpected(typeMismatch("Object<" + c.bindings->types().nameOf(id) + ">", v));
    }
    auto p = c.objects->get(*ref, id);
    if (!p) {
        return std::unexpected(p.error());
    }
    return std::static_pointer_cast<T>(*p);
}

// 객체 결과: shared_ptr<T> → 등록 → ObjectRef (객체 수 한도)
template <class T>
Result<Value> objectResult(std::shared_ptr<T> obj, CallContext& c) {
    using U = std::remove_cv_t<T>;
    if (!obj) {
        return Value();
    }
    const TypeId id = c.bindings != nullptr ? c.bindings->classId<U>() : 0;
    if (id == 0) {
        return notRegistered(typeid(U).name());
    }
    if (c.resources != nullptr) {
        if (auto r = c.resources->acquireObject(); !r) {
            return std::unexpected(r.error());
        }
    }
    const ClassBinding* cls = c.bindings->findClass(id);
    return Value(c.objects->add(id, std::const_pointer_cast<U>(std::move(obj)), c.context, false,
                                cls != nullptr ? cls->finalizer : nullptr));
}

enum class ArgKind { Value, Span, ObjectPtr, ObjectRef, ObjectShared };

template <class P>
constexpr ArgKind argKind() {
    using D = std::remove_cvref_t<P>;
    if constexpr (ValueLike<D>) {
        return ArgKind::Value;
    } else if constexpr (IsValueSpan<D>::value) {
        return ArgKind::Span;
    } else if constexpr (std::is_pointer_v<D> && std::is_class_v<std::remove_pointer_t<D>>) {
        return ArgKind::ObjectPtr;
    } else if constexpr (IsSharedPtr<D>::value) {
        return ArgKind::ObjectShared;
    } else if constexpr (std::is_class_v<D>) {
        return ArgKind::ObjectRef;
    } else {
        static_assert(kAlwaysFalse<P>, "Semantoryta: unsupported native parameter type");
        return ArgKind::Value;
    }
}

template <class D, ArgKind K>
struct ArgElement {
    using type = D;
};
template <class D>
struct ArgElement<D, ArgKind::Span> {
    using type = typename IsValueSpan<D>::Element;
};
template <class D>
struct ArgElement<D, ArgKind::ObjectPtr> {
    using type = std::remove_pointer_t<D>;
};
template <class D>
struct ArgElement<D, ArgKind::ObjectShared> {
    using type = typename IsSharedPtr<D>::Element;
};

template <class P>
struct ArgConv {
    using D = std::remove_cvref_t<P>;
    static constexpr ArgKind kKind = argKind<P>();
    // 저장: 값 = D, Span = vector<Element> (호출 동안 수명 보장), 객체 = shared_ptr<요소>
    using Element = typename ArgElement<D, kKind>::type;
    using Storage = std::conditional_t<kKind == ArgKind::Value, D,
                                       std::conditional_t<kKind == ArgKind::Span, std::vector<Element>,
                                                          std::shared_ptr<Element>>>;

    static Result<Storage> get(const Value& v, CallContext& c) {
        if constexpr (kKind == ArgKind::Value) {
            return ValueTraits<D>::fromValue(v, c);
        } else if constexpr (kKind == ArgKind::Span) {
            return ValueTraits<std::vector<Element>>::fromValue(v, c);
        } else if constexpr (kKind == ArgKind::ObjectPtr) {
            if (v.isNull()) {
                return Storage{}; // nullptr 허용 (포인터 인자)
            }
            return objectArg<Element>(v, c);
        } else {
            return objectArg<Element>(v, c);
        }
    }
    static decltype(auto) pass(Storage& s) {
        if constexpr (kKind == ArgKind::Value) {
            if constexpr (std::is_lvalue_reference_v<P>) {
                return static_cast<P>(s);
            } else {
                return static_cast<D&&>(s);
            }
        } else if constexpr (kKind == ArgKind::Span) {
            return std::span<const Element>(s.data(), s.size());
        } else if constexpr (kKind == ArgKind::ObjectPtr) {
            return static_cast<D>(s.get());
        } else if constexpr (kKind == ArgKind::ObjectShared) {
            return static_cast<D>(s);
        } else {
            return static_cast<P>(*s);
        }
    }
    static std::string typeName(const BindingRegistry* r);
};

[[nodiscard]] std::string classTypeName(const BindingRegistry* r, std::type_index t);

template <class P>
std::string ArgConv<P>::typeName(const BindingRegistry* r) {
    if constexpr (kKind == ArgKind::Value) {
        return ValueTraits<D>::typeName(r);
    } else if constexpr (kKind == ArgKind::Span) {
        return "Array<" + ValueTraits<Element>::typeName(r) + ">";
    } else {
        std::string n = "Object<" + classTypeName(r, std::type_index(typeid(std::remove_cv_t<Element>))) + ">";
        return kKind == ArgKind::ObjectPtr ? "Optional<" + n + ">" : n;
    }
}

template <class R>
struct RetConv {
    static Result<Value> to(R&& r, CallContext& c) {
        using D = std::remove_cvref_t<R>;
        if constexpr (IsResult<D>::value) {
            if (!r) {
                return std::unexpected(r.error());
            }
            using Inner = typename IsResult<D>::ValueT;
            if constexpr (std::is_void_v<Inner>) {
                return Value();
            } else {
                return RetConv<Inner>::to(std::move(*r), c);
            }
        } else if constexpr (ValueLike<D>) {
            return ValueTraits<D>::toValue(r, c);
        } else if constexpr (IsSharedPtr<D>::value) {
            return objectResult(std::forward<R>(r), c);
        } else if constexpr (std::is_pointer_v<D>) {
            static_assert(kAlwaysFalse<R>, "Semantoryta: returning raw pointers is ambiguous (ownership) — "
                                           "return std::shared_ptr<T>, T by value, or an ObjectRef");
            return Value();
        } else if constexpr (std::is_class_v<D>) {
            return objectResult(std::make_shared<D>(std::forward<R>(r)), c);
        } else {
            static_assert(kAlwaysFalse<R>, "Semantoryta: unsupported native return type");
            return Value();
        }
    }
    static std::string typeName(const BindingRegistry* reg) {
        using D = std::remove_cvref_t<R>;
        if constexpr (IsResult<D>::value) {
            using Inner = typename IsResult<D>::ValueT;
            if constexpr (std::is_void_v<Inner>) {
                return "Null";
            } else {
                return RetConv<Inner>::typeName(reg);
            }
        } else if constexpr (ValueLike<D>) {
            return ValueTraits<D>::typeName(reg);
        } else if constexpr (IsSharedPtr<D>::value) {
            return "Object<" + classTypeName(reg, std::type_index(typeid(typename IsSharedPtr<D>::Element))) + ">";
        } else {
            return "Object<" + classTypeName(reg, std::type_index(typeid(D))) + ">";
        }
    }
};
template <>
struct RetConv<void> {
    static std::string typeName(const BindingRegistry*) { return "Null"; }
};

// 함수 시그니처
template <class F>
struct FnTraits : FnTraits<decltype(&std::remove_cvref_t<F>::operator())> {};
template <class R, class... A>
struct FnTraits<R(A...)> {
    using Ret = R;
    using Args = std::tuple<A...>;
};
template <class R, class... A>
struct FnTraits<R (*)(A...)> : FnTraits<R(A...)> {};
template <class R, class... A>
struct FnTraits<R (*)(A...) noexcept> : FnTraits<R(A...)> {};
template <class R, class... A>
struct FnTraits<R(A...) noexcept> : FnTraits<R(A...)> {};
template <class C, class R, class... A>
struct FnTraits<R (C::*)(A...) const> : FnTraits<R(A...)> {};
template <class C, class R, class... A>
struct FnTraits<R (C::*)(A...)> : FnTraits<R(A...)> {};
template <class C, class R, class... A>
struct FnTraits<R (C::*)(A...) const noexcept> : FnTraits<R(A...)> {};
template <class C, class R, class... A>
struct FnTraits<R (C::*)(A...) noexcept> : FnTraits<R(A...)> {};

// 멤버 함수 포인터
template <class M>
struct MethodTraits;
template <class C, class R, class... A>
struct MethodTraits<R (C::*)(A...)> {
    using Class = C;
    using Ret = R;
    using Args = std::tuple<A...>;
    static constexpr bool kConst = false;
};
template <class C, class R, class... A>
struct MethodTraits<R (C::*)(A...) const> : MethodTraits<R (C::*)(A...)> {
    static constexpr bool kConst = true;
};
template <class C, class R, class... A>
struct MethodTraits<R (C::*)(A...) noexcept> : MethodTraits<R (C::*)(A...)> {};
template <class C, class R, class... A>
struct MethodTraits<R (C::*)(A...) const noexcept> : MethodTraits<R (C::*)(A...)> {
    static constexpr bool kConst = true;
};

template <class Tuple>
struct DropFirst;
template <class First, class... Rest>
struct DropFirst<std::tuple<First, Rest...>> {
    using Type = std::tuple<Rest...>;
};
template <>
struct DropFirst<std::tuple<>> {
    using Type = std::tuple<>;
};

template <class Tuple>
constexpr bool firstIsCallContext() {
    if constexpr (std::tuple_size_v<Tuple> == 0) {
        return false;
    } else {
        return std::is_same_v<std::tuple_element_t<0, Tuple>, CallContext&>;
    }
}

template <class Tuple>
constexpr bool isRawSignature() {
    if constexpr (std::tuple_size_v<Tuple> != 2) {
        return false;
    } else {
        return std::is_same_v<std::tuple_element_t<0, Tuple>, CallContext&> &&
               std::is_same_v<std::remove_cvref_t<std::tuple_element_t<1, Tuple>>, std::span<const Value>>;
    }
}

// 인자들을 차례로 변환한다 (첫 실패에서 멈춘다)
template <class... P, usize... I>
Result<std::tuple<typename ArgConv<P>::Storage...>> convertArgs([[maybe_unused]] CallContext& c,
                                                                [[maybe_unused]] std::span<const Value> args,
                                                                [[maybe_unused]] const FunctionInfo& info,
                                                                std::index_sequence<I...>) {
    std::optional<Error> err;
    std::tuple<std::optional<typename ArgConv<P>::Storage>...> tmp;
    (
        [&] {
            if (err) {
                return;
            }
            auto r = ArgConv<P>::get(args[I], c);
            if (!r) {
                err = argumentError(r.error(), info.qualified, I + (info.isMethod ? 0 : 1),
                                    I < info.params.size() ? std::string_view(info.params[I].name)
                                                           : std::string_view());
                return;
            }
            std::get<I>(tmp).emplace(std::move(*r));
        }(),
        ...);
    if (err) {
        return std::unexpected(std::move(*err));
    }
    return std::tuple<typename ArgConv<P>::Storage...>(std::move(*std::get<I>(tmp))...);
}

template <class Ret, class... P, class Invoke, usize... I>
Result<Value> invokeWith(Invoke& inv, CallContext& c, std::span<const Value> args, const FunctionInfo& info,
                         std::index_sequence<I...> seq) {
    auto storage = convertArgs<P...>(c, args, info, seq);
    if (!storage) {
        return std::unexpected(storage.error());
    }
    if constexpr (std::is_void_v<Ret>) {
        inv(c, ArgConv<P>::pass(std::get<I>(*storage))...);
        return Value();
    } else {
        return RetConv<Ret>::to(inv(c, ArgConv<P>::pass(std::get<I>(*storage))...), c);
    }
}

template <class... P, usize... I>
bool acceptsArgs([[maybe_unused]] CallContext& c, [[maybe_unused]] std::span<const Value> args,
                 std::index_sequence<I...>) {
    return ((I >= args.size() || ArgConv<P>::get(args[I], c).has_value()) && ...);
}

template <class Ret, class ArgsTuple>
struct Wrapper;

template <class Ret, class... P>
struct Wrapper<Ret, std::tuple<P...>> {
    // inv: (CallContext&, P...) -> Ret
    template <class Invoke>
    static NativeOverload make(Invoke inv, FunctionInfo info, const BindingRegistry* reg, usize skipNames = 0) {
        constexpr usize n = sizeof...(P);
        std::vector<std::string> types{ArgConv<P>::typeName(reg)...};
        info.params.resize(n);
        for (usize i = 0; i < n; ++i) {
            if (info.params[i].name.empty()) {
                info.params[i].name = i == 0 && info.isMethod ? "self" : "arg" + std::to_string(i + 1 - skipNames);
            }
            info.params[i].type = types[i];
        }
        info.returnType = RetConv<Ret>::typeName(reg);
        NativeOverload ov;
        u32 defaults = 0;
        for (const ParamInfo& p : info.params) {
            defaults += p.defaultValue ? 1u : 0u;
        }
        ov.minArgs = static_cast<u32>(n) - defaults;
        ov.maxArgs = static_cast<u32>(n);
        ov.info = std::move(info);
        ov.callback = [inv = std::move(inv), fi = ov.info](CallContext& c,
                                                           std::span<const Value> args) mutable -> Result<Value> {
            return invokeWith<Ret, P...>(inv, c, args, fi, std::index_sequence_for<P...>{});
        };
        ov.accepts = [](CallContext& c, std::span<const Value> args) {
            return acceptsArgs<P...>(c, args, std::index_sequence_for<P...>{});
        };
        return ov;
    }
};

// 자유 함수 · 람다 → NativeOverload
template <class F>
NativeOverload makeOverload(F f, FunctionInfo info, const BindingRegistry* reg) {
    using T = FnTraits<std::remove_cvref_t<F>>;
    using Args = typename T::Args;
    using Ret = typename T::Ret;
    if constexpr (isRawSignature<Args>()) {
        NativeOverload ov;
        info.variadic = true;
        info.returnType = "Any";
        ov.minArgs = 0;
        ov.maxArgs = kVariadic;
        ov.info = std::move(info);
        ov.callback = [f = std::move(f)](CallContext& c, std::span<const Value> args) mutable -> Result<Value> {
            return RetConv<Ret>::to(f(c, args), c);
        };
        return ov;
    } else if constexpr (firstIsCallContext<Args>()) {
        using Rest = typename DropFirst<Args>::Type;
        return Wrapper<Ret, Rest>::make(
            [f = std::move(f)](CallContext& c, auto&&... a) -> Ret { return f(c, std::forward<decltype(a)>(a)...); },
            std::move(info), reg);
    } else {
        return Wrapper<Ret, Args>::make(
            [f = std::move(f)](CallContext&, auto&&... a) -> Ret { return f(std::forward<decltype(a)>(a)...); },
            std::move(info), reg);
    }
}

[[nodiscard]] FunctionInfo infoFrom(std::string name, std::string qualified, const FunctionOptions& o);
// options.defaults 를 끝 인자들에 붙인다 (Wrapper 가 params 를 늘린 뒤)
void applyDefaults(NativeOverload& ov, const FunctionOptions& o);

} // namespace detail

// ---------------------------------------------------------------------------------------------------------------
// 빌더
// ---------------------------------------------------------------------------------------------------------------

template <class T>
class ClassBuilder {
public:
    ClassBuilder(BindingRegistry& reg, ClassBinding* cls) : m_reg(reg), m_cls(cls) {}

    ClassBuilder& doc(std::string d) {
        if (m_cls != nullptr) {
            m_cls->doc = std::move(d);
        }
        return *this;
    }

    // 생성자 — 스크립트에서 ClassName.new(…) / ClassName(…)
    template <class... A>
    ClassBuilder& constructor(FunctionOptions o = {}) {
        return constructorFn([](A... a) { return std::make_shared<T>(std::move(a)...); }, std::move(o));
    }
    // 공장 함수 — std::shared_ptr<T> 또는 T 를 돌려준다
    template <class F>
    ClassBuilder& constructorFn(F factory, FunctionOptions o = {}) {
        if (m_cls == nullptr) {
            return *this;
        }
        if (!m_cls->constructor) {
            NativeFunction fn;
            fn.name = "new";
            fn.module = m_cls->module;
            fn.qualified = m_cls->name + ".new";
            m_cls->constructor = std::move(fn);
        }
        auto ov = detail::makeOverload(std::move(factory), detail::infoFrom("new", m_cls->name + ".new", o), &m_reg);
        detail::applyDefaults(ov, o);
        BindingRegistry::addOverload(*m_cls->constructor, std::move(ov));
        return *this;
    }

    template <class M>
        requires std::is_member_function_pointer_v<M>
    ClassBuilder& method(std::string name, M pm, FunctionOptions o = {}) {
        if (m_cls == nullptr) {
            return *this;
        }
        using MT = detail::MethodTraits<M>;
        using Self = std::conditional_t<MT::kConst, const T&, T&>;
        NativeFunction* fn = methodSlot(m_cls->methods, name);
        FunctionInfo info = detail::infoFrom(name, m_cls->name + "." + name, o);
        info.isMethod = true;
        info.params.insert(info.params.begin(), ParamInfo{"self", "", false, std::nullopt, {}});
        auto ov = makeMethod<typename MT::Ret, Self>(pm, std::move(info), std::type_identity<typename MT::Args>{});
        detail::applyDefaults(ov, o);
        BindingRegistry::addOverload(*fn, std::move(ov));
        return *this;
    }

    // 자유 함수를 메서드로 — 첫 인자가 T& / const T& / T*
    template <class F>
    ClassBuilder& methodFn(std::string name, F f, FunctionOptions o = {}) {
        if (m_cls == nullptr) {
            return *this;
        }
        NativeFunction* fn = methodSlot(m_cls->methods, name);
        FunctionInfo info = detail::infoFrom(name, m_cls->name + "." + name, o);
        info.isMethod = true;
        info.params.insert(info.params.begin(), ParamInfo{"self", "", false, std::nullopt, {}});
        auto ov = detail::makeOverload(std::move(f), std::move(info), &m_reg);
        detail::applyDefaults(ov, o);
        BindingRegistry::addOverload(*fn, std::move(ov));
        return *this;
    }

    template <class F>
    ClassBuilder& staticMethod(std::string name, F f, FunctionOptions o = {}) {
        if (m_cls == nullptr) {
            return *this;
        }
        NativeFunction* fn = methodSlot(m_cls->staticMethods, name);
        auto ov = detail::makeOverload(std::move(f), detail::infoFrom(name, m_cls->name + "." + name, o), &m_reg);
        detail::applyDefaults(ov, o);
        BindingRegistry::addOverload(*fn, std::move(ov));
        return *this;
    }

    // 데이터 멤버 (읽기 · 쓰기) 또는 const 게터 멤버 함수 (읽기 전용)
    template <class P>
    ClassBuilder& property(std::string name, P p, FunctionOptions o = {}) {
        if (m_cls == nullptr) {
            return *this;
        }
        if constexpr (std::is_member_object_pointer_v<P>) {
            using M = std::remove_cvref_t<decltype(std::declval<T&>().*p)>;
            auto getter = [p](const T& self) -> M { return self.*p; };
            if constexpr (std::is_const_v<std::remove_reference_t<decltype(std::declval<T&>().*p)>>) {
                return addProperty(std::move(name), getter, nullptr, std::move(o));
            } else {
                auto setter = [p](T& self, M v) { self.*p = std::move(v); };
                return addProperty(std::move(name), getter, setter, std::move(o));
            }
        } else {
            static_assert(std::is_member_function_pointer_v<P>, "property: data member or getter member function");
            auto getter = [p](const T& self) { return (self.*p)(); };
            return addProperty(std::move(name), getter, nullptr, std::move(o));
        }
    }
    // 게터 · 세터 (멤버 함수 포인터 또는 자유 함수)
    template <class G, class S>
    ClassBuilder& property(std::string name, G getter, S setter, FunctionOptions o = {}) {
        if constexpr (std::is_member_function_pointer_v<G> && std::is_member_function_pointer_v<S>) {
            using V = std::remove_cvref_t<typename detail::MethodTraits<G>::Ret>;
            return addProperty(
                std::move(name), [getter](const T& self) { return (self.*getter)(); },
                [setter](T& self, V v) { (self.*setter)(std::move(v)); }, std::move(o));
        } else {
            return addProperty(std::move(name), std::move(getter), std::move(setter), std::move(o));
        }
    }

    // 객체가 지워질 때 (스크립트 참조 0 · 명시적 destroy · 컨텍스트 소멸) 부른다 — 그 뒤 T 의 소멸자
    ClassBuilder& onDestroy(std::function<void(T&)> f) {
        if (m_cls != nullptr && f) {
            m_cls->finalizer = [f = std::move(f)](void* p) { f(*static_cast<T*>(p)); };
        }
        return *this;
    }

    [[nodiscard]] TypeId typeId() const noexcept { return m_cls != nullptr ? m_cls->type : 0; }

private:
    NativeFunction* methodSlot(std::vector<NativeFunction>& list, const std::string& name) {
        for (NativeFunction& f : list) {
            if (f.name == name) {
                return &f;
            }
        }
        NativeFunction f;
        f.name = name;
        f.module = m_cls->module;
        f.qualified = m_cls->name + "." + name;
        list.push_back(std::move(f));
        return &list.back();
    }

    template <class Ret, class Self, class M, class... A>
    NativeOverload makeMethod(M pm, FunctionInfo info, std::type_identity<std::tuple<A...>>) {
        return detail::Wrapper<Ret, std::tuple<Self, A...>>::make(
            [pm](CallContext&, Self self, auto&&... a) -> Ret {
                return (self.*pm)(std::forward<decltype(a)>(a)...);
            },
            std::move(info), &m_reg, 1);
    }

    template <class G, class S>
    ClassBuilder& addProperty(std::string name, G getter, S setter, FunctionOptions o) {
        if (m_cls->findProperty(name) != nullptr) {
            m_reg.recordError("class '" + m_cls->name + "': duplicate property '" + name + "'");
            return *this;
        }
        PropertyBinding prop;
        prop.name = name;
        prop.doc = o.doc;
        prop.getter.name = name;
        prop.getter.module = m_cls->module;
        prop.getter.qualified = m_cls->name + "." + name;
        FunctionInfo gi = detail::infoFrom(name, prop.getter.qualified, o);
        gi.isMethod = true;
        gi.params = {ParamInfo{"self", "", false, std::nullopt, {}}};
        BindingRegistry::addOverload(prop.getter, detail::makeOverload(std::move(getter), std::move(gi), &m_reg));
        prop.type = prop.getter.info().returnType;
        if constexpr (!std::is_same_v<S, std::nullptr_t>) {
            NativeFunction set;
            set.name = name;
            set.module = m_cls->module;
            set.qualified = m_cls->name + "." + name;
            FunctionInfo si = detail::infoFrom(name, set.qualified, o);
            si.isMethod = true;
            si.params = {ParamInfo{"self", "", false, std::nullopt, {}}, ParamInfo{"value", "", false, std::nullopt, {}}};
            BindingRegistry::addOverload(set, detail::makeOverload(std::move(setter), std::move(si), &m_reg));
            prop.setter = std::move(set);
        }
        m_cls->properties.push_back(std::move(prop));
        return *this;
    }

    BindingRegistry& m_reg;
    ClassBinding* m_cls;
};

class ModuleBuilder {
public:
    ModuleBuilder(BindingRegistry& reg, NativeModule* m) : m_reg(reg), m_module(m) {}

    template <class F>
    ModuleBuilder& function(std::string name, F&& f, FunctionOptions o = {}) {
        if (m_module == nullptr) {
            return *this;
        }
        using Fn = std::decay_t<F>;
        NativeFunction& fn = m_reg.addFunction(*m_module, name);
        auto ov = detail::makeOverload<Fn>(Fn(std::forward<F>(f)), detail::infoFrom(name, fn.qualified, o), &m_reg);
        detail::applyDefaults(ov, o);
        BindingRegistry::addOverload(fn, std::move(ov));
        return *this;
    }
    // 직접 만든 콜백 (가변 인자 · 특수 변환)
    ModuleBuilder& rawFunction(std::string name, NativeCallback cb, FunctionInfo info);
    ModuleBuilder& constant(std::string name, Value v, std::string doc = {});
    ModuleBuilder& doc(std::string d);
    ModuleBuilder& permission(std::string p); // import 에 필요한 권한
    ModuleBuilder& version(std::string v);

    template <class T>
    ClassBuilder<T> cls(std::string name) {
        return m_reg.registerClass<T>(std::move(name), m_module != nullptr ? m_module->name : std::string());
    }
    template <class E>
    ModuleBuilder& enumeration(std::string name, std::initializer_list<std::pair<std::string_view, E>> values,
                               std::string doc = {}) {
        m_reg.registerEnum<E>(std::move(name), values, m_module != nullptr ? m_module->name : std::string(),
                              std::move(doc));
        return *this;
    }

private:
    BindingRegistry& m_reg;
    NativeModule* m_module;
};

template <class T>
ClassBuilder<T> BindingRegistry::registerClass(std::string name, std::string module) {
    ClassBinding* c = addClass(std::move(name), std::move(module), std::type_index(typeid(T)));
    return ClassBuilder<T>(*this, c);
}

template <class E>
TypeId BindingRegistry::registerEnum(std::string name, std::initializer_list<std::pair<std::string_view, E>> values,
                                     std::string module, std::string doc) {
    std::vector<EnumeratorInfo> items;
    for (const auto& [n, v] : values) {
        items.push_back(EnumeratorInfo{std::string(n), static_cast<i64>(v), {}});
    }
    return addEnum(std::move(name), std::move(items), std::move(module), std::move(doc), std::type_index(typeid(E)));
}

template <class E>
Result<E> enumFromValue(const Value& v, CallContext& c) {
    const TypeId id = c.bindings != nullptr ? c.bindings->enumIdOf(std::type_index(typeid(E))) : 0;
    if (const EnumValue* e = v.get_if<EnumValue>()) {
        if (id != 0 && e->type != id) {
            return std::unexpected(typeMismatch(enumTypeName<E>(c.bindings), v));
        }
        return static_cast<E>(e->value);
    }
    auto i = v.toInt64();
    if (!i) {
        return std::unexpected(typeMismatch(enumTypeName<E>(c.bindings), v));
    }
    if (id != 0) {
        auto info = c.bindings->types().find(id);
        bool known = false;
        for (const EnumeratorInfo& en : info->enumerators) {
            known = known || en.value == *i;
        }
        if (!known) {
            return std::unexpected(Error{ErrorCode::TypeError,
                                         "value " + std::to_string(*i) + " is not a member of " + info->name, {}, {}, {}});
        }
    }
    return static_cast<E>(*i);
}

template <class E>
Result<Value> enumToValue(E e, CallContext& c) {
    const TypeId id = c.bindings != nullptr ? c.bindings->enumIdOf(std::type_index(typeid(E))) : 0;
    if (id == 0) {
        return Value(static_cast<i64>(e));
    }
    return Value(EnumValue{id, static_cast<i64>(e)});
}

template <class E>
std::string enumTypeName(const BindingRegistry* r) {
    const TypeId id = r != nullptr ? r->enumIdOf(std::type_index(typeid(E))) : 0;
    return id != 0 ? "Enum<" + r->types().nameOf(id) + ">" : "Int64";
}

} // namespace semantoryta
