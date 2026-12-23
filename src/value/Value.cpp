#include <semantoryta/value/Value.hpp>

#include <cmath>
#include <cstring>
#include <format>

namespace semantoryta {

namespace {

constexpr std::array<std::string_view, static_cast<usize>(kLastValueType) + 1> kTypeNames{
    "Null",    "Bool",   "Int8",   "Int16",      "Int32",   "Int64",     "UInt8",        "UInt16",
    "UInt32",  "UInt64", "Float32", "Float64",   "String",  "Bytes",     "Array",        "Map",
    "Object",  "Function", "Handle", "Enum",     "Custom",  "Vector2",   "Vector3",      "Vector4",
    "Quaternion", "Matrix4", "Transform", "Color", "EntityHandle", "ResourceHandle"};

const Value& nullValue() noexcept {
    static const Value v;
    return v;
}

constexpr f64 kMaxExactDouble = 9007199254740992.0; // 2^53

} // namespace

std::string_view valueTypeName(ValueType t) noexcept {
    const auto i = static_cast<usize>(t);
    return i < kTypeNames.size() ? kTypeNames[i] : std::string_view("?");
}

Error typeMismatch(std::string_view expected, const Value& actual, std::string_view what) {
    std::string msg = what.empty() ? std::format("expected {}, got {}", expected, actual.typeName())
                                   : std::format("{}: expected {}, got {}", what, expected, actual.typeName());
    return Error{ErrorCode::TypeError, std::move(msg), {}, {}, {}};
}
Error typeMismatch(ValueType expected, const Value& actual, std::string_view what) {
    return typeMismatch(valueTypeName(expected), actual, what);
}

namespace detail {

Error numericRange(std::string_view target, const Value& v) {
    return Error{ErrorCode::TypeError, std::format("value {} does not fit in {}", v.toDisplayString(), target), {}, {},
                 {}};
}

Result<i64> valueToInt64(const Value& v) {
    switch (v.type()) {
    case ValueType::Int8:
        return *v.get_if<i8>();
    case ValueType::Int16:
        return *v.get_if<i16>();
    case ValueType::Int32:
        return *v.get_if<i32>();
    case ValueType::Int64:
        return *v.get_if<i64>();
    case ValueType::UInt8:
        return *v.get_if<u8>();
    case ValueType::UInt16:
        return *v.get_if<u16>();
    case ValueType::UInt32:
        return *v.get_if<u32>();
    case ValueType::UInt64: {
        const u64 u = *v.get_if<u64>();
        if (u > static_cast<u64>(std::numeric_limits<i64>::max())) {
            return std::unexpected(numericRange("Int64", v));
        }
        return static_cast<i64>(u);
    }
    case ValueType::Float32:
    case ValueType::Float64: {
        const f64 d = v.type() == ValueType::Float32 ? static_cast<f64>(*v.get_if<f32>()) : *v.get_if<f64>();
        // [-2^63, 2^63) 의 정확한 정수만
        if (!(d >= -9223372036854775808.0 && d < 9223372036854775808.0) || std::trunc(d) != d) {
            return std::unexpected(numericRange("Int64", v));
        }
        return static_cast<i64>(d);
    }
    default:
        return std::unexpected(typeMismatch("integer", v));
    }
}

Result<u64> valueToUInt64(const Value& v) {
    switch (v.type()) {
    case ValueType::UInt8:
        return *v.get_if<u8>();
    case ValueType::UInt16:
        return *v.get_if<u16>();
    case ValueType::UInt32:
        return *v.get_if<u32>();
    case ValueType::UInt64:
        return *v.get_if<u64>();
    case ValueType::Float32:
    case ValueType::Float64: {
        const f64 d = v.type() == ValueType::Float32 ? static_cast<f64>(*v.get_if<f32>()) : *v.get_if<f64>();
        if (!(d >= 0.0 && d < 18446744073709551616.0) || std::trunc(d) != d) {
            return std::unexpected(numericRange("UInt64", v));
        }
        return static_cast<u64>(d);
    }
    default: {
        auto i = valueToInt64(v);
        if (!i) {
            return std::unexpected(i.error().code == ErrorCode::TypeError && !v.isNumber() ? typeMismatch("integer", v)
                                                                                            : i.error());
        }
        if (*i < 0) {
            return std::unexpected(numericRange("UInt64", v));
        }
        return static_cast<u64>(*i);
    }
    }
}

Result<f64> valueToDouble(const Value& v) {
    switch (v.type()) {
    case ValueType::Float32:
        return static_cast<f64>(*v.get_if<f32>());
    case ValueType::Float64:
        return *v.get_if<f64>();
    case ValueType::UInt64: {
        const u64 u = *v.get_if<u64>();
        if (static_cast<f64>(u) > kMaxExactDouble) {
            return std::unexpected(numericRange("Float64 (exact)", v));
        }
        return static_cast<f64>(u);
    }
    default: {
        if (!v.isInteger()) {
            return std::unexpected(typeMismatch("number", v));
        }
        const i64 i = *valueToInt64(v);
        const f64 d = static_cast<f64>(i);
        if (d > kMaxExactDouble || d < -kMaxExactDouble) {
            return std::unexpected(numericRange("Float64 (exact)", v));
        }
        return d;
    }
    }
}

} // namespace detail

Value Value::bytes(std::vector<u8> b) {
    Value v;
    v.m_data = std::make_shared<const std::vector<u8>>(std::move(b));
    return v;
}
Value Value::bytes(std::span<const u8> b) {
    return bytes(std::vector<u8>(b.begin(), b.end()));
}
Value Value::array(Array items) {
    Value v;
    v.m_data = std::make_shared<Array>(std::move(items));
    return v;
}
Value Value::array(std::initializer_list<Value> items) {
    return array(Array(items));
}
Value Value::map() {
    return map(Map{});
}

Value Value::map(Map entries) {
    Value v;
    v.m_data = std::make_shared<Map>(std::move(entries));
    return v;
}
Value Value::map(std::initializer_list<std::pair<Value, Value>> entries) {
    Map m;
    m.reserve(entries.size());
    for (const auto& [k, val] : entries) {
        bool replaced = false;
        for (MapEntry& e : m) {
            if (e.key == k) {
                e.value = val;
                replaced = true;
                break;
            }
        }
        if (!replaced) {
            m.push_back(MapEntry{k, val});
        }
    }
    return map(std::move(m));
}

bool Value::isInteger() const noexcept {
    const ValueType t = type();
    return t >= ValueType::Int8 && t <= ValueType::UInt64;
}
bool Value::isFloat() const noexcept {
    return type() == ValueType::Float32 || type() == ValueType::Float64;
}

Result<bool> Value::toBool() const {
    if (const bool* b = get_if<bool>()) {
        return *b;
    }
    return std::unexpected(typeMismatch(ValueType::Bool, *this));
}
Result<i64> Value::toInt64() const {
    return detail::valueToInt64(*this);
}
Result<u64> Value::toUInt64() const {
    return detail::valueToUInt64(*this);
}
Result<f64> Value::toDouble() const {
    return detail::valueToDouble(*this);
}
Result<std::string_view> Value::toStringView() const {
    if (const std::string* s = string()) {
        return std::string_view(*s);
    }
    return std::unexpected(typeMismatch(ValueType::String, *this));
}

const std::string* Value::string() const noexcept {
    const auto* p = std::get_if<std::shared_ptr<const std::string>>(&m_data);
    return p != nullptr ? p->get() : nullptr;
}
const std::vector<u8>* Value::byteBuffer() const noexcept {
    const auto* p = std::get_if<std::shared_ptr<const std::vector<u8>>>(&m_data);
    return p != nullptr ? p->get() : nullptr;
}
const Value::Array* Value::arrayItems() const noexcept {
    const auto* p = std::get_if<std::shared_ptr<Array>>(&m_data);
    return p != nullptr ? p->get() : nullptr;
}
const Value::Map* Value::mapEntries() const noexcept {
    const auto* p = std::get_if<std::shared_ptr<Map>>(&m_data);
    return p != nullptr ? p->get() : nullptr;
}
const CustomValue* Value::custom() const noexcept {
    const auto* p = std::get_if<std::shared_ptr<const CustomValue>>(&m_data);
    return p != nullptr ? p->get() : nullptr;
}

Value::Array* Value::mutableArray() {
    auto* p = std::get_if<std::shared_ptr<Array>>(&m_data);
    if (p == nullptr) {
        return nullptr;
    }
    if (p->use_count() > 1) {
        *p = std::make_shared<Array>(**p);
    }
    return p->get();
}
Value::Map* Value::mutableMap() {
    auto* p = std::get_if<std::shared_ptr<Map>>(&m_data);
    if (p == nullptr) {
        return nullptr;
    }
    if (p->use_count() > 1) {
        *p = std::make_shared<Map>(**p);
    }
    return p->get();
}

usize Value::size() const noexcept {
    if (const Array* a = arrayItems()) {
        return a->size();
    }
    if (const Map* m = mapEntries()) {
        return m->size();
    }
    if (const std::string* s = string()) {
        return s->size();
    }
    if (const std::vector<u8>* b = byteBuffer()) {
        return b->size();
    }
    return 0;
}

const Value& Value::at(usize index) const noexcept {
    const Array* a = arrayItems();
    if (a == nullptr || index >= a->size()) {
        return nullValue();
    }
    return (*a)[index];
}

const Value* Value::get(const Value& key) const noexcept {
    const Map* m = mapEntries();
    if (m == nullptr) {
        return nullptr;
    }
    for (const MapEntry& e : *m) {
        if (e.key == key) {
            return &e.value;
        }
    }
    return nullptr;
}
const Value* Value::get(std::string_view key) const noexcept {
    const Map* m = mapEntries();
    if (m == nullptr) {
        return nullptr;
    }
    for (const MapEntry& e : *m) {
        if (const std::string* s = e.key.string(); s != nullptr && *s == key) {
            return &e.value;
        }
    }
    return nullptr;
}

Result<> Value::set(Value key, Value value) {
    Map* m = mutableMap();
    if (m == nullptr) {
        return makeError(ErrorCode::InvalidState, std::format("set on {} (not a Map)", typeName()));
    }
    for (MapEntry& e : *m) {
        if (e.key == key) {
            e.value = std::move(value);
            return {};
        }
    }
    m->push_back(MapEntry{std::move(key), std::move(value)});
    return {};
}

Result<> Value::push(Value item) {
    Array* a = mutableArray();
    if (a == nullptr) {
        return makeError(ErrorCode::InvalidState, std::format("push on {} (not an Array)", typeName()));
    }
    a->push_back(std::move(item));
    return {};
}

bool operator==(const Value& a, const Value& b) noexcept {
    if (a.m_data.index() != b.m_data.index()) {
        return false;
    }
    switch (a.type()) {
    case ValueType::String:
        return *a.string() == *b.string();
    case ValueType::Bytes:
        return *a.byteBuffer() == *b.byteBuffer();
    case ValueType::Array:
        return *a.arrayItems() == *b.arrayItems();
    case ValueType::Map:
        return *a.mapEntries() == *b.mapEntries();
    case ValueType::Custom:
        return *a.custom() == *b.custom();
    case ValueType::Float32:
        return *a.get_if<f32>() == *b.get_if<f32>(); // NaN != NaN (IEEE)
    case ValueType::Float64:
        return *a.get_if<f64>() == *b.get_if<f64>();
    default:
        return a.m_data == b.m_data;
    }
}

bool Value::numericEquals(const Value& o) const noexcept {
    if (!isNumber() || !o.isNumber()) {
        return *this == o;
    }
    if (isInteger() && o.isInteger()) {
        auto a = toInt64();
        auto b = o.toInt64();
        if (a && b) {
            return *a == *b;
        }
        auto ua = toUInt64();
        auto ub = o.toUInt64();
        return ua && ub && *ua == *ub;
    }
    const f64 a = isFloat() ? (type() == ValueType::Float32 ? static_cast<f64>(*get_if<f32>()) : *get_if<f64>())
                            : (toInt64() ? static_cast<f64>(*toInt64()) : static_cast<f64>(*toUInt64()));
    const f64 b = o.isFloat()
                      ? (o.type() == ValueType::Float32 ? static_cast<f64>(*o.get_if<f32>()) : *o.get_if<f64>())
                      : (o.toInt64() ? static_cast<f64>(*o.toInt64()) : static_cast<f64>(*o.toUInt64()));
    return a == b;
}

Value Value::deepCopy() const {
    switch (type()) {
    case ValueType::Array: {
        Array out;
        out.reserve(arrayItems()->size());
        for (const Value& v : *arrayItems()) {
            out.push_back(v.deepCopy());
        }
        return array(std::move(out));
    }
    case ValueType::Map: {
        Map out;
        out.reserve(mapEntries()->size());
        for (const MapEntry& e : *mapEntries()) {
            out.push_back(MapEntry{e.key.deepCopy(), e.value.deepCopy()});
        }
        return map(std::move(out));
    }
    case ValueType::String:
        return Value(std::string(*string()));
    case ValueType::Bytes:
        return bytes(std::vector<u8>(*byteBuffer()));
    default:
        return *this;
    }
}

std::string Value::toDisplayString() const {
    switch (type()) {
    case ValueType::Null:
        return "null";
    case ValueType::Bool:
        return *get_if<bool>() ? "true" : "false";
    case ValueType::Int8:
    case ValueType::Int16:
    case ValueType::Int32:
    case ValueType::Int64:
        return std::to_string(*toInt64());
    case ValueType::UInt8:
    case ValueType::UInt16:
    case ValueType::UInt32:
    case ValueType::UInt64:
        return std::to_string(*toUInt64());
    case ValueType::Float32:
        return std::format("{}", *get_if<f32>());
    case ValueType::Float64:
        return std::format("{}", *get_if<f64>());
    case ValueType::String:
        return *string();
    case ValueType::Bytes:
        return std::format("<bytes {}>", byteBuffer()->size());
    case ValueType::Array: {
        std::string s = "[";
        bool first = true;
        for (const Value& v : *arrayItems()) {
            if (!first) {
                s += ", ";
            }
            first = false;
            s += v.isString() ? std::format("\"{}\"", *v.string()) : v.toDisplayString();
        }
        return s + "]";
    }
    case ValueType::Map: {
        std::string s = "{";
        bool first = true;
        for (const MapEntry& e : *mapEntries()) {
            if (!first) {
                s += ", ";
            }
            first = false;
            s += e.key.toDisplayString() + ": " +
                 (e.value.isString() ? std::format("\"{}\"", *e.value.string()) : e.value.toDisplayString());
        }
        return s + "}";
    }
    case ValueType::Object: {
        const auto* o = get_if<ObjectRef>();
        return std::format("<object type={} id={}>", o->type, o->id);
    }
    case ValueType::Function: {
        const auto* f = get_if<FunctionRef>();
        return std::format("<function ctx={} id={}>", f->context, f->id);
    }
    case ValueType::Handle: {
        const auto* h = get_if<Handle>();
        return std::format("<handle type={} id={} gen={}>", h->type, h->id, h->generation);
    }
    case ValueType::Enum: {
        const auto* e = get_if<EnumValue>();
        return std::format("<enum type={} {}>", e->type, e->value);
    }
    case ValueType::Custom:
        return std::format("<custom type={}>", custom()->type);
    case ValueType::Vector2: {
        const auto* v = get_if<Vector2>();
        return std::format("Vector2({}, {})", v->x, v->y);
    }
    case ValueType::Vector3: {
        const auto* v = get_if<Vector3>();
        return std::format("Vector3({}, {}, {})", v->x, v->y, v->z);
    }
    case ValueType::Vector4: {
        const auto* v = get_if<Vector4>();
        return std::format("Vector4({}, {}, {}, {})", v->x, v->y, v->z, v->w);
    }
    case ValueType::Quaternion: {
        const auto* v = get_if<Quaternion>();
        return std::format("Quaternion({}, {}, {}, {})", v->x, v->y, v->z, v->w);
    }
    case ValueType::Matrix4:
        return "Matrix4(...)";
    case ValueType::Transform: {
        const auto* t = get_if<Transform>();
        return std::format("Transform(pos=({}, {}, {}))", t->position.x, t->position.y, t->position.z);
    }
    case ValueType::Color: {
        const auto* c = get_if<Color>();
        return std::format("Color({}, {}, {}, {})", c->r, c->g, c->b, c->a);
    }
    case ValueType::EntityHandle: {
        const auto* e = get_if<EntityHandle>();
        return std::format("<entity {}:{} world={}>", e->id, e->generation, e->world);
    }
    case ValueType::ResourceHandle: {
        const auto* r = get_if<ResourceHandle>();
        return std::format("<resource type={} id={}>", r->type, r->id);
    }
    }
    return "?";
}

} // namespace semantoryta
