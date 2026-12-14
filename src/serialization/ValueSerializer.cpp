#include <semantoryta/serialization/ValueSerializer.hpp>

#include <algorithm>
#include <cstring>
#include <limits>
#include <format>

#include <axiontela/serialization/ByteStream.hpp>

namespace semantoryta {

namespace {

constexpr u8 kMagic[4] = {'S', 'M', 'V', '1'};

Result<> encodeRec(const Value& v, axiontela::ByteWriter& w, const ValueCodecOptions& o, u32 depth,
                   std::string& path) {
    if (depth > o.maxDepth) {
        return makeError(ErrorCode::LimitExceeded, std::format("{}: value nested deeper than {}", path, o.maxDepth));
    }
    const ValueType t = v.type();
    w.u8v(static_cast<u8>(t));
    switch (t) {
    case ValueType::Null:
        return {};
    case ValueType::Bool:
        w.u8v(*v.get_if<bool>() ? 1 : 0);
        return {};
    case ValueType::Int8:
    case ValueType::Int16:
    case ValueType::Int32:
    case ValueType::Int64:
        w.varI(*v.toInt64());
        return {};
    case ValueType::UInt8:
    case ValueType::UInt16:
    case ValueType::UInt32:
    case ValueType::UInt64:
        w.varU(*v.toUInt64());
        return {};
    case ValueType::Float32:
        w.f32le(*v.get_if<f32>());
        return {};
    case ValueType::Float64:
        w.f64le(*v.get_if<f64>());
        return {};
    case ValueType::String:
        w.string(*v.string());
        return {};
    case ValueType::Bytes:
        w.varU(v.byteBuffer()->size());
        w.bytes(*v.byteBuffer());
        return {};
    case ValueType::Array: {
        const auto& items = *v.arrayItems();
        w.varU(items.size());
        for (usize i = 0; i < items.size(); ++i) {
            const usize mark = path.size();
            path += std::format("[{}]", i);
            if (auto r = encodeRec(items[i], w, o, depth + 1, path); !r) {
                return r;
            }
            path.resize(mark);
        }
        return {};
    }
    case ValueType::Map: {
        const auto& entries = *v.mapEntries();
        w.varU(entries.size());
        for (const MapEntry& e : entries) {
            const usize mark = path.size();
            path += e.key.isString() ? std::format(".{}", *e.key.string()) : std::format("[{}]", e.key.toDisplayString());
            if (auto r = encodeRec(e.key, w, o, depth + 1, path); !r) {
                return r;
            }
            if (auto r = encodeRec(e.value, w, o, depth + 1, path); !r) {
                return r;
            }
            path.resize(mark);
        }
        return {};
    }
    case ValueType::Object: {
        if (!o.allowReferences) {
            return makeError(ErrorCode::TypeError,
                             std::format("{}: Object is not serializable (native object reference)", path.empty() ? "value" : path));
        }
        const auto* r = v.get_if<ObjectRef>();
        w.varU(r->id);
        w.varU(r->type);
        return {};
    }
    case ValueType::Function: {
        if (!o.allowReferences) {
            return makeError(ErrorCode::TypeError,
                             std::format("{}: Function is not serializable (live function reference)", path.empty() ? "value" : path));
        }
        const auto* r = v.get_if<FunctionRef>();
        w.varU(r->context);
        w.varU(r->id);
        return {};
    }
    case ValueType::Handle:
    case ValueType::EntityHandle:
    case ValueType::ResourceHandle:
    case ValueType::Enum: {
        if (!o.allowHandles) {
            return makeError(ErrorCode::TypeError,
                             std::format("{}: {} is not serializable with allowHandles = false", path.empty() ? "value" : path,
                                         v.typeName()));
        }
        if (const auto* h = v.get_if<Handle>()) {
            w.varU(h->type);
            w.varU(h->generation);
            w.varU(h->id);
        } else if (const auto* e = v.get_if<EntityHandle>()) {
            w.varU(e->id);
            w.varU(e->generation);
            w.varU(e->world);
        } else if (const auto* r = v.get_if<ResourceHandle>()) {
            w.varU(r->id);
            w.varU(r->type);
            w.varU(r->generation);
        } else {
            const auto* en = v.get_if<EnumValue>();
            w.varU(en->type);
            w.varI(en->value);
        }
        return {};
    }
    case ValueType::Custom: {
        const CustomValue* c = v.custom();
        w.varU(c->type);
        w.varU(c->encoded.size());
        w.bytes(c->encoded);
        return {};
    }
    case ValueType::Vector2: {
        const auto* x = v.get_if<Vector2>();
        w.f32le(x->x);
        w.f32le(x->y);
        return {};
    }
    case ValueType::Vector3: {
        const auto* x = v.get_if<Vector3>();
        w.f32le(x->x);
        w.f32le(x->y);
        w.f32le(x->z);
        return {};
    }
    case ValueType::Vector4: {
        const auto* x = v.get_if<Vector4>();
        w.f32le(x->x);
        w.f32le(x->y);
        w.f32le(x->z);
        w.f32le(x->w);
        return {};
    }
    case ValueType::Quaternion: {
        const auto* x = v.get_if<Quaternion>();
        w.f32le(x->x);
        w.f32le(x->y);
        w.f32le(x->z);
        w.f32le(x->w);
        return {};
    }
    case ValueType::Matrix4:
        for (f32 f : v.get_if<Matrix4>()->m) {
            w.f32le(f);
        }
        return {};
    case ValueType::Transform: {
        const auto* x = v.get_if<Transform>();
        for (f32 f : {x->position.x, x->position.y, x->position.z, x->rotation.x, x->rotation.y, x->rotation.z,
                      x->rotation.w, x->scale.x, x->scale.y, x->scale.z}) {
            w.f32le(f);
        }
        return {};
    }
    case ValueType::Color: {
        const auto* x = v.get_if<Color>();
        w.f32le(x->r);
        w.f32le(x->g);
        w.f32le(x->b);
        w.f32le(x->a);
        return {};
    }
    }
    return makeError(ErrorCode::InternalError, "unknown value type");
}

class Decoder {
public:
    Decoder(std::span<const u8> bytes, const ValueCodecOptions& o) : m_r(bytes), m_o(o) {}

    Result<Value> value(u32 depth) {
        if (depth > m_o.maxDepth) {
            return bad("nested too deep");
        }
        const u8 tag = m_r.u8v();
        if (m_r.error() || tag > static_cast<u8>(kLastValueType)) {
            return bad("bad value tag");
        }
        const auto t = static_cast<ValueType>(tag);
        switch (t) {
        case ValueType::Null:
            return Value();
        case ValueType::Bool: {
            const u8 b = m_r.u8v();
            if (b > 1) {
                return bad("bad bool");
            }
            return check(Value(b == 1));
        }
        case ValueType::Int8:
            return narrowSigned<i8>();
        case ValueType::Int16:
            return narrowSigned<i16>();
        case ValueType::Int32:
            return narrowSigned<i32>();
        case ValueType::Int64:
            return check(Value(m_r.varI()));
        case ValueType::UInt8:
            return narrowUnsigned<u8>();
        case ValueType::UInt16:
            return narrowUnsigned<u16>();
        case ValueType::UInt32:
            return narrowUnsigned<u32>();
        case ValueType::UInt64:
            return check(Value(m_r.varU()));
        case ValueType::Float32:
            return check(Value(m_r.f32le()));
        case ValueType::Float64:
            return check(Value(m_r.f64le()));
        case ValueType::String: {
            auto n = count();
            if (!n) {
                return std::unexpected(n.error());
            }
            const u8* p = m_r.take(*n);
            if (p == nullptr) {
                return bad("truncated string");
            }
            return Value(std::string(reinterpret_cast<const char*>(p), *n));
        }
        case ValueType::Bytes: {
            auto n = count();
            if (!n) {
                return std::unexpected(n.error());
            }
            const u8* p = m_r.take(*n);
            if (p == nullptr) {
                return bad("truncated bytes");
            }
            return Value::bytes(std::span<const u8>(p, *n));
        }
        case ValueType::Array: {
            auto n = count();
            if (!n) {
                return std::unexpected(n.error());
            }
            Value::Array items;
            items.reserve(std::min<usize>(*n, 4096));
            for (usize i = 0; i < *n; ++i) {
                auto item = value(depth + 1);
                if (!item) {
                    return item;
                }
                items.push_back(std::move(*item));
            }
            return Value::array(std::move(items));
        }
        case ValueType::Map: {
            auto n = count();
            if (!n) {
                return std::unexpected(n.error());
            }
            Value::Map entries;
            entries.reserve(std::min<usize>(*n, 4096));
            for (usize i = 0; i < *n; ++i) {
                auto k = value(depth + 1);
                if (!k) {
                    return k;
                }
                auto val = value(depth + 1);
                if (!val) {
                    return val;
                }
                entries.push_back(MapEntry{std::move(*k), std::move(*val)});
            }
            return Value::map(std::move(entries));
        }
        case ValueType::Object: {
            if (!m_o.allowReferences) {
                return bad("Object reference in serialized data (not allowed)");
            }
            ObjectRef r;
            r.id = m_r.varU();
            r.type = static_cast<TypeId>(m_r.varU());
            return check(Value(r));
        }
        case ValueType::Function: {
            if (!m_o.allowReferences) {
                return bad("Function reference in serialized data (not allowed)");
            }
            FunctionRef r;
            r.context = m_r.varU();
            r.id = m_r.varU();
            return check(Value(r));
        }
        case ValueType::Handle:
        case ValueType::EntityHandle:
        case ValueType::ResourceHandle:
        case ValueType::Enum: {
            if (!m_o.allowHandles) {
                return bad("handle in serialized data (not allowed)");
            }
            if (t == ValueType::Handle) {
                Handle h;
                h.type = u32v();
                h.generation = u32v();
                h.id = m_r.varU();
                return check(Value(h));
            }
            if (t == ValueType::EntityHandle) {
                EntityHandle e;
                e.id = m_r.varU();
                e.generation = u32v();
                e.world = u32v();
                return check(Value(e));
            }
            if (t == ValueType::ResourceHandle) {
                ResourceHandle r;
                r.id = m_r.varU();
                r.type = u32v();
                r.generation = u32v();
                return check(Value(r));
            }
            EnumValue e;
            e.type = u32v();
            e.value = m_r.varI();
            return check(Value(e));
        }
        case ValueType::Custom: {
            CustomValue c;
            c.type = u32v();
            auto n = count();
            if (!n) {
                return std::unexpected(n.error());
            }
            const u8* p = m_r.take(*n);
            if (p == nullptr) {
                return bad("truncated custom value");
            }
            c.encoded.assign(p, p + *n);
            return Value(std::move(c));
        }
        case ValueType::Vector2:
            return check(Value(Vector2{m_r.f32le(), m_r.f32le()}));
        case ValueType::Vector3: {
            Vector3 x;
            x.x = m_r.f32le();
            x.y = m_r.f32le();
            x.z = m_r.f32le();
            return check(Value(x));
        }
        case ValueType::Vector4: {
            Vector4 x;
            x.x = m_r.f32le();
            x.y = m_r.f32le();
            x.z = m_r.f32le();
            x.w = m_r.f32le();
            return check(Value(x));
        }
        case ValueType::Quaternion: {
            Quaternion x;
            x.x = m_r.f32le();
            x.y = m_r.f32le();
            x.z = m_r.f32le();
            x.w = m_r.f32le();
            return check(Value(x));
        }
        case ValueType::Matrix4: {
            Matrix4 m;
            for (f32& f : m.m) {
                f = m_r.f32le();
            }
            return check(Value(m));
        }
        case ValueType::Transform: {
            Transform x;
            x.position = {m_r.f32le(), m_r.f32le(), m_r.f32le()};
            x.rotation.x = m_r.f32le();
            x.rotation.y = m_r.f32le();
            x.rotation.z = m_r.f32le();
            x.rotation.w = m_r.f32le();
            x.scale = {m_r.f32le(), m_r.f32le(), m_r.f32le()};
            return check(Value(x));
        }
        case ValueType::Color: {
            Color c;
            c.r = m_r.f32le();
            c.g = m_r.f32le();
            c.b = m_r.f32le();
            c.a = m_r.f32le();
            return check(Value(c));
        }
        }
        return bad("bad value tag");
    }

    [[nodiscard]] bool atEnd() const noexcept { return m_r.atEnd(); }

private:
    std::unexpected<Error> bad(std::string_view what) const {
        return makeError(ErrorCode::IntegrityError, std::format("serialized value: {} (at byte {})", what, m_r.position()));
    }
    Result<Value> check(Value v) const {
        if (m_r.error()) {
            return bad("truncated");
        }
        return v;
    }
    u32 u32v() {
        const u64 x = m_r.varU();
        if (x > 0xFFFFFFFFull) {
            m_r.fail();
        }
        return static_cast<u32>(x);
    }
    Result<usize> count() {
        const u64 n = m_r.varU();
        if (m_r.error()) {
            return bad("truncated length");
        }
        // 항목 · 바이트마다 적어도 1 바이트가 남아 있어야 한다 (거짓 길이로 큰 할당을 유도하지 못하게)
        if (n > m_o.maxElements || n > m_r.remaining()) {
            return bad("length too large");
        }
        m_elements += static_cast<usize>(n);
        if (m_elements > m_o.maxElements) {
            return bad("too many elements");
        }
        return static_cast<usize>(n);
    }
    template <class T>
    Result<Value> narrowSigned() {
        const i64 x = m_r.varI();
        if (x < std::numeric_limits<T>::min() || x > std::numeric_limits<T>::max()) {
            return bad("integer out of range");
        }
        return check(Value(static_cast<T>(x)));
    }
    template <class T>
    Result<Value> narrowUnsigned() {
        const u64 x = m_r.varU();
        if (x > std::numeric_limits<T>::max()) {
            return bad("integer out of range");
        }
        return check(Value(static_cast<T>(x)));
    }

    axiontela::ByteReader m_r;
    const ValueCodecOptions& m_o;
    usize m_elements = 0;
};

} // namespace

Result<> encodeValueBody(const Value& v, std::vector<u8>& out, const ValueCodecOptions& options) {
    axiontela::ByteWriter w(out);
    std::string path;
    return encodeRec(v, w, options, 0, path);
}

Result<std::vector<u8>> encodeValue(const Value& v, const ValueCodecOptions& options) {
    std::vector<u8> out(std::begin(kMagic), std::end(kMagic));
    if (auto r = encodeValueBody(v, out, options); !r) {
        return std::unexpected(r.error());
    }
    return out;
}

Result<Value> decodeValue(std::span<const u8> bytes, const ValueCodecOptions& options) {
    if (bytes.size() > options.maxBytes) {
        return makeError(ErrorCode::LimitExceeded, "serialized value too large");
    }
    if (bytes.size() < 4 || std::memcmp(bytes.data(), kMagic, 4) != 0) {
        return makeError(ErrorCode::IntegrityError, "serialized value: missing SMV1 header");
    }
    Decoder d(bytes.subspan(4), options);
    auto v = d.value(0);
    if (!v) {
        return v;
    }
    if (!d.atEnd()) {
        return makeError(ErrorCode::IntegrityError, "serialized value: trailing bytes");
    }
    return v;
}

Result<> checkSerializable(const Value& v, const ValueCodecOptions& options) {
    std::vector<u8> scratch;
    return encodeValueBody(v, scratch, options);
}

} // namespace semantoryta
