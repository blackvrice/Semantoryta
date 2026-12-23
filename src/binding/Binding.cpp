#include <semantoryta/binding/Binding.hpp>

#include <algorithm>
#include <exception>
#include <format>

namespace semantoryta {

namespace detail {

Result<> checkStringLimit(const std::string& s, CallContext& c) {
    if (c.limits != nullptr && c.limits->stringBytes != 0 && s.size() > c.limits->stringBytes) {
        return makeError(ErrorCode::LimitExceeded,
                         std::format("string of {} bytes exceeds the limit ({})", s.size(), c.limits->stringBytes));
    }
    return {};
}

Result<> checkArrayLimit(usize n, CallContext& c) {
    if (c.limits != nullptr && c.limits->arrayLength != 0 && n > c.limits->arrayLength) {
        return makeError(ErrorCode::LimitExceeded,
                         std::format("array of {} items exceeds the limit ({})", n, c.limits->arrayLength));
    }
    return {};
}

Result<f32> mathComponent(const Value& v, std::string_view field, usize index, std::string_view type) {
    const Value* c = nullptr;
    if (v.isMap()) {
        c = v.get(field);
    } else if (v.isArray() && index < v.size()) {
        c = &v.at(index);
    }
    if (c == nullptr) {
        return std::unexpected(typeMismatch(type, v));
    }
    auto f = c->as<f32>();
    if (!f) {
        Error e = f.error();
        e.message = std::format("{}.{}: {}", type, field, e.message);
        return std::unexpected(std::move(e));
    }
    return *f;
}

Error argumentError(const Error& inner, std::string_view function, usize index, std::string_view name) {
    Error e = inner;
    if (name.empty()) {
        e.message = std::format("{}: argument {}: {}", function, index, inner.message);
    } else {
        e.message = std::format("{}: argument {} ('{}'): {}", function, index, name, inner.message);
    }
    return e;
}

std::unexpected<Error> notRegistered(std::string_view what) {
    return makeError(ErrorCode::NativeBindingError, std::format("C++ type '{}' is not a registered class", what));
}

std::string classTypeName(const BindingRegistry* r, std::type_index t) {
    if (r != nullptr) {
        if (const TypeId id = r->classIdOf(t); id != 0) {
            return r->types().nameOf(id);
        }
    }
    return t.name();
}

FunctionInfo infoFrom(std::string name, std::string qualified, const FunctionOptions& o) {
    FunctionInfo info;
    info.name = std::move(name);
    info.qualified = std::move(qualified);
    info.doc = o.doc;
    info.permission = o.permission;
    info.deprecated = o.deprecated;
    info.deprecationMessage = o.deprecationMessage;
    info.thread = o.thread;
    info.since = o.since;
    for (usize i = 0; i < o.params.size(); ++i) {
        ParamInfo p;
        p.name = o.params[i];
        if (i < o.paramDocs.size()) {
            p.doc = o.paramDocs[i];
        }
        info.params.push_back(std::move(p));
    }
    return info;
}

void applyDefaults(NativeOverload& ov, const FunctionOptions& o) {
    if (o.defaults.empty() || ov.maxArgs == kVariadic) {
        return;
    }
    auto& params = ov.info.params;
    const usize k = std::min(o.defaults.size(), params.size());
    for (usize i = 0; i < k; ++i) {
        ParamInfo& p = params[params.size() - k + i];
        p.defaultValue = o.defaults[o.defaults.size() - k + i];
        p.optional = true;
    }
    u32 defaults = 0;
    for (const ParamInfo& p : params) {
        defaults += p.defaultValue ? 1u : 0u;
    }
    ov.minArgs = static_cast<u32>(params.size()) - defaults;
}

} // namespace detail

// --- 수학 타입 변환 (정확한 타입 · Map {x,y,…} · Array [x,y,…]) ---------------------------------------------

Result<Vector2> ValueTraits<Vector2>::fromValue(const Value& v, CallContext&) {
    if (const auto* x = v.get_if<Vector2>()) {
        return *x;
    }
    Vector2 r;
    auto a = detail::mathComponent(v, "x", 0, "Vector2");
    auto b = detail::mathComponent(v, "y", 1, "Vector2");
    if (!a || !b) {
        return std::unexpected(!a ? a.error() : b.error());
    }
    r.x = *a;
    r.y = *b;
    return r;
}
Result<Vector3> ValueTraits<Vector3>::fromValue(const Value& v, CallContext&) {
    if (const auto* x = v.get_if<Vector3>()) {
        return *x;
    }
    Vector3 r;
    for (usize i = 0; i < 3; ++i) {
        auto c = detail::mathComponent(v, std::array<std::string_view, 3>{"x", "y", "z"}[i], i, "Vector3");
        if (!c) {
            return std::unexpected(c.error());
        }
        (i == 0 ? r.x : i == 1 ? r.y : r.z) = *c;
    }
    return r;
}
Result<Vector4> ValueTraits<Vector4>::fromValue(const Value& v, CallContext&) {
    if (const auto* x = v.get_if<Vector4>()) {
        return *x;
    }
    Vector4 r;
    f32* out[4] = {&r.x, &r.y, &r.z, &r.w};
    constexpr std::array<std::string_view, 4> names{"x", "y", "z", "w"};
    for (usize i = 0; i < 4; ++i) {
        auto c = detail::mathComponent(v, names[i], i, "Vector4");
        if (!c) {
            return std::unexpected(c.error());
        }
        *out[i] = *c;
    }
    return r;
}
Result<Quaternion> ValueTraits<Quaternion>::fromValue(const Value& v, CallContext&) {
    if (const auto* x = v.get_if<Quaternion>()) {
        return *x;
    }
    Quaternion r;
    f32* out[4] = {&r.x, &r.y, &r.z, &r.w};
    constexpr std::array<std::string_view, 4> names{"x", "y", "z", "w"};
    for (usize i = 0; i < 4; ++i) {
        auto c = detail::mathComponent(v, names[i], i, "Quaternion");
        if (!c) {
            return std::unexpected(c.error());
        }
        *out[i] = *c;
    }
    return r;
}
Result<Color> ValueTraits<Color>::fromValue(const Value& v, CallContext&) {
    if (const auto* x = v.get_if<Color>()) {
        return *x;
    }
    Color r;
    f32* out[4] = {&r.r, &r.g, &r.b, &r.a};
    constexpr std::array<std::string_view, 4> names{"r", "g", "b", "a"};
    for (usize i = 0; i < 4; ++i) {
        if (i == 3 && v.isMap() && v.get(std::string_view("a")) == nullptr) {
            break; // 알파 생략 = 1
        }
        if (i == 3 && v.isArray() && v.size() == 3) {
            break;
        }
        auto c = detail::mathComponent(v, names[i], i, "Color");
        if (!c) {
            return std::unexpected(c.error());
        }
        *out[i] = *c;
    }
    return r;
}
Result<Matrix4> ValueTraits<Matrix4>::fromValue(const Value& v, CallContext&) {
    if (const auto* x = v.get_if<Matrix4>()) {
        return *x;
    }
    if (!v.isArray() || v.size() != 16) {
        return std::unexpected(typeMismatch("Matrix4 (or Array of 16 numbers)", v));
    }
    Matrix4 m;
    for (usize i = 0; i < 16; ++i) {
        auto f = v.at(i).as<f32>();
        if (!f) {
            return std::unexpected(f.error());
        }
        m.m[i] = *f;
    }
    return m;
}
Result<Transform> ValueTraits<Transform>::fromValue(const Value& v, CallContext& c) {
    if (const auto* x = v.get_if<Transform>()) {
        return *x;
    }
    if (!v.isMap()) {
        return std::unexpected(typeMismatch("Transform", v));
    }
    Transform t;
    if (const Value* p = v.get("position")) {
        auto r = ValueTraits<Vector3>::fromValue(*p, c);
        if (!r) {
            return std::unexpected(r.error());
        }
        t.position = *r;
    }
    if (const Value* p = v.get("rotation")) {
        auto r = ValueTraits<Quaternion>::fromValue(*p, c);
        if (!r) {
            return std::unexpected(r.error());
        }
        t.rotation = *r;
    }
    if (const Value* p = v.get("scale")) {
        auto r = ValueTraits<Vector3>::fromValue(*p, c);
        if (!r) {
            return std::unexpected(r.error());
        }
        t.scale = *r;
    }
    return t;
}

#define SEMANTORYTA_EXACT_FROM(T)                                                                                      \
    Result<T> ValueTraits<T>::fromValue(const Value& v, CallContext&) {                                                \
        if (const auto* x = v.get_if<T>()) {                                                                           \
            return *x;                                                                                                 \
        }                                                                                                              \
        return std::unexpected(typeMismatch(#T, v));                                                                   \
    }
SEMANTORYTA_EXACT_FROM(Handle)
SEMANTORYTA_EXACT_FROM(EntityHandle)
SEMANTORYTA_EXACT_FROM(ResourceHandle)
SEMANTORYTA_EXACT_FROM(FunctionRef)
#undef SEMANTORYTA_EXACT_FROM

Result<ObjectRef> ValueTraits<ObjectRef>::fromValue(const Value& v, CallContext&) {
    if (const auto* x = v.get_if<ObjectRef>()) {
        return *x;
    }
    return std::unexpected(typeMismatch("Object", v));
}

// --- NativeFunction -----------------------------------------------------------------------------------------

Result<Value> NativeFunction::call(CallContext& ctx, std::span<const Value> args) const {
    const auto n = static_cast<u32>(args.size());
    const NativeOverload* chosen = nullptr;
    std::vector<Value> filled;
    std::span<const Value> use = args;

    const auto prepare = [&](const NativeOverload& ov) -> std::span<const Value> {
        if (ov.maxArgs == kVariadic || n >= ov.maxArgs) {
            return args;
        }
        filled.assign(args.begin(), args.end());
        for (u32 i = n; i < ov.maxArgs; ++i) {
            filled.push_back(*ov.info.params[i].defaultValue);
        }
        return std::span<const Value>(filled);
    };

    usize candidates = 0;
    for (const NativeOverload& ov : overloads) {
        if (n >= ov.minArgs && (ov.maxArgs == kVariadic || n <= ov.maxArgs)) {
            ++candidates;
        }
    }
    if (candidates == 0) {
        std::string sigs;
        for (const NativeOverload& ov : overloads) {
            std::string s = "(";
            for (usize i = 0; i < ov.info.params.size(); ++i) {
                s += (i ? ", " : "") + ov.info.params[i].name + ": " + ov.info.params[i].type +
                     (ov.info.params[i].defaultValue ? "?" : "");
            }
            sigs += "\n  " + qualified + s + ")";
        }
        return makeError(ErrorCode::TypeError,
                         std::format("{}: no overload takes {} argument(s); expected:{}", qualified, n, sigs));
    }
    for (const NativeOverload& ov : overloads) {
        if (n < ov.minArgs || (ov.maxArgs != kVariadic && n > ov.maxArgs)) {
            continue;
        }
        if (candidates == 1) {
            chosen = &ov;
            use = prepare(ov);
            break;
        }
        std::span<const Value> candidateArgs = prepare(ov);
        if (!ov.accepts || ov.accepts(ctx, candidateArgs)) {
            chosen = &ov;
            use = candidateArgs;
            break;
        }
    }
    if (chosen == nullptr) {
        std::string got;
        for (usize i = 0; i < args.size(); ++i) {
            got += (i ? ", " : "") + std::string(args[i].typeName());
        }
        return makeError(ErrorCode::TypeError, std::format("{}: no overload matches argument types ({})", qualified, got));
    }
    CallContext local = ctx;
    local.function = qualified;
    try {
        return chosen->callback(local, use);
    } catch (const std::exception& e) {
        return makeError(ErrorCode::NativeBindingError, std::format("{}: native exception: {}", qualified, e.what()));
    } catch (...) {
        return makeError(ErrorCode::NativeBindingError, std::format("{}: unknown native exception", qualified));
    }
}

std::vector<std::string> NativeFunction::requiredPermissions() const {
    std::vector<std::string> out;
    for (const NativeOverload& ov : overloads) {
        if (!ov.info.permission.empty() &&
            std::find(out.begin(), out.end(), ov.info.permission) == out.end()) {
            out.push_back(ov.info.permission);
        }
    }
    return out;
}

const NativeFunction* ClassBinding::findMethod(std::string_view n) const {
    for (const NativeFunction& f : methods) {
        if (f.name == n) {
            return &f;
        }
    }
    return nullptr;
}
const NativeFunction* ClassBinding::findStatic(std::string_view n) const {
    for (const NativeFunction& f : staticMethods) {
        if (f.name == n) {
            return &f;
        }
    }
    return nullptr;
}
const PropertyBinding* ClassBinding::findProperty(std::string_view n) const {
    for (const PropertyBinding& p : properties) {
        if (p.name == n) {
            return &p;
        }
    }
    return nullptr;
}
const NativeFunction* NativeModule::findFunction(std::string_view n) const {
    for (const NativeFunction& f : functions) {
        if (f.name == n) {
            return &f;
        }
    }
    return nullptr;
}

// --- BindingRegistry ---------------------------------------------------------------------------------------

BindingRegistry::BindingRegistry(TypeRegistry& types) : m_types(types) {}

void BindingRegistry::recordError(std::string message) {
    m_errors.push_back(std::move(message));
}

NativeModule* BindingRegistry::moduleForBuild(const std::string& name) {
    if (m_frozen) {
        recordError(std::format("module '{}': registration after the registry was frozen (create contexts after "
                                "all bindings are registered)",
                                name));
        return nullptr;
    }
    for (NativeModule& m : m_modules) {
        if (m.name == name) {
            return &m;
        }
    }
    NativeModule m;
    m.name = name;
    m_modules.push_back(std::move(m));
    return &m_modules.back();
}

ModuleBuilder BindingRegistry::module(std::string name) {
    return ModuleBuilder(*this, moduleForBuild(name));
}

NativeFunction& BindingRegistry::addFunction(NativeModule& m, std::string name) {
    for (NativeFunction& f : m.functions) {
        if (f.name == name) {
            return f;
        }
    }
    NativeFunction f;
    f.module = m.name;
    f.qualified = m.name.empty() ? name : m.name + "." + name;
    f.name = std::move(name);
    m.functions.push_back(std::move(f));
    return m.functions.back();
}

void BindingRegistry::addOverload(NativeFunction& fn, NativeOverload ov) {
    fn.overloads.push_back(std::move(ov));
}

ClassBinding* BindingRegistry::addClass(std::string name, std::string module, std::type_index cppType) {
    NativeModule* m = moduleForBuild(module);
    if (m == nullptr) {
        return nullptr;
    }
    if (m_classByCpp.contains(cppType)) {
        recordError(std::format("class '{}': this C++ type is already registered", name));
        return nullptr;
    }
    auto id = m_types.addClass(name, module);
    if (!id) {
        recordError(id.error().message);
        return nullptr;
    }
    ClassBinding c;
    c.name = std::move(name);
    c.module = std::move(module);
    c.type = *id;
    c.cppType = cppType;
    m_classes.push_back(std::move(c));
    m_classByCpp.emplace(cppType, *id);
    m->classes.push_back(*id);
    return &m_classes.back();
}

TypeId BindingRegistry::addEnum(std::string name, std::vector<EnumeratorInfo> values, std::string module,
                                std::string doc, std::type_index cppType) {
    NativeModule* m = moduleForBuild(module);
    if (m == nullptr) {
        return 0;
    }
    auto id = m_types.addEnum(std::move(name), std::move(values), module, std::move(doc));
    if (!id) {
        recordError(id.error().message);
        return 0;
    }
    m_enumByCpp.emplace(cppType, *id);
    m->enums.push_back(*id);
    return *id;
}

const NativeModule* BindingRegistry::findModule(std::string_view name) const {
    for (const NativeModule& m : m_modules) {
        if (m.name == name) {
            return &m;
        }
    }
    return nullptr;
}

std::vector<const NativeModule*> BindingRegistry::modules() const {
    std::vector<const NativeModule*> out;
    for (const NativeModule& m : m_modules) {
        out.push_back(&m);
    }
    std::sort(out.begin(), out.end(), [](const NativeModule* a, const NativeModule* b) { return a->name < b->name; });
    return out;
}

const ClassBinding* BindingRegistry::findClass(TypeId id) const {
    for (const ClassBinding& c : m_classes) {
        if (c.type == id) {
            return &c;
        }
    }
    return nullptr;
}

const ClassBinding* BindingRegistry::findClass(std::string_view name) const {
    for (const ClassBinding& c : m_classes) {
        if (c.name == name) {
            return &c;
        }
    }
    return nullptr;
}

TypeId BindingRegistry::classIdOf(std::type_index t) const {
    auto it = m_classByCpp.find(t);
    return it != m_classByCpp.end() ? it->second : 0;
}

TypeId BindingRegistry::enumIdOf(std::type_index t) const {
    auto it = m_enumByCpp.find(t);
    return it != m_enumByCpp.end() ? it->second : 0;
}

Result<> BindingRegistry::validate() const {
    if (m_errors.empty()) {
        return {};
    }
    std::string all;
    for (const std::string& e : m_errors) {
        all += (all.empty() ? "" : "; ") + e;
    }
    return makeError(ErrorCode::NativeBindingError, std::format("binding registration failed: {}", all));
}

// --- ModuleBuilder --------------------------------------------------------------------------------------------

ModuleBuilder& ModuleBuilder::rawFunction(std::string name, NativeCallback cb, FunctionInfo info) {
    if (m_module == nullptr) {
        return *this;
    }
    NativeFunction& fn = m_reg.addFunction(*m_module, name);
    NativeOverload ov;
    info.name = name;
    info.qualified = fn.qualified;
    info.variadic = true;
    ov.minArgs = 0;
    for (const ParamInfo& p : info.params) {
        ov.minArgs += (p.optional || p.defaultValue) ? 0u : 1u;
    }
    ov.maxArgs = kVariadic;
    ov.info = std::move(info);
    ov.callback = std::move(cb);
    BindingRegistry::addOverload(fn, std::move(ov));
    return *this;
}

ModuleBuilder& ModuleBuilder::constant(std::string name, Value v, std::string doc) {
    if (m_module != nullptr) {
        for (const ConstantBinding& c : m_module->constants) {
            if (c.name == name) {
                m_reg.recordError(std::format("module '{}': duplicate constant '{}'", m_module->name, name));
                return *this;
            }
        }
        m_module->constants.push_back(ConstantBinding{std::move(name), std::move(v), std::move(doc)});
    }
    return *this;
}

ModuleBuilder& ModuleBuilder::doc(std::string d) {
    if (m_module != nullptr) {
        m_module->doc = std::move(d);
    }
    return *this;
}

ModuleBuilder& ModuleBuilder::permission(std::string p) {
    if (m_module != nullptr) {
        if (!p.empty() && !isValidPermissionName(p)) {
            m_reg.recordError(std::format("module '{}': invalid permission '{}'", m_module->name, p));
        }
        m_module->permission = std::move(p);
    }
    return *this;
}

ModuleBuilder& ModuleBuilder::version(std::string v) {
    if (m_module != nullptr) {
        m_module->version = std::move(v);
    }
    return *this;
}

} // namespace semantoryta
