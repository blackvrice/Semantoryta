#include <semantoryta/isolation/Isolation.hpp>

#include <format>

#include <semantoryta/serialization/ValueSerializer.hpp>

namespace semantoryta::isolation {

namespace {
ValueCodecOptions frameCodec() {
    ValueCodecOptions o;
    o.allowHandles = true;
    o.allowReferences = false; // 프로세스 경계: 객체 · 함수 참조는 넘지 않는다
    o.maxDepth = 64;
    o.maxBytes = kMaxFrameBytes;
    return o;
}
} // namespace

Result<std::vector<u8>> encodeFrame(const Value& message) {
    auto body = encodeValue(message, frameCodec());
    if (!body) {
        return std::unexpected(body.error());
    }
    if (body->size() > kMaxFrameBytes) {
        return makeError(ErrorCode::LimitExceeded, std::format("IPC message of {} bytes exceeds {}", body->size(), kMaxFrameBytes));
    }
    std::vector<u8> out;
    out.reserve(body->size() + 4);
    const auto n = static_cast<u32>(body->size());
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<u8>((n >> (8 * i)) & 0xFFu));
    }
    out.insert(out.end(), body->begin(), body->end());
    return out;
}

Result<Value> readFrame(const ReadExactFn& read) {
    u8 hdr[4];
    if (!read(hdr, 4)) {
        return makeError(ErrorCode::WorkerCrashed, "IPC channel closed");
    }
    const u32 n = static_cast<u32>(hdr[0]) | (static_cast<u32>(hdr[1]) << 8) | (static_cast<u32>(hdr[2]) << 16) |
                  (static_cast<u32>(hdr[3]) << 24);
    if (n == 0 || n > kMaxFrameBytes) {
        return makeError(ErrorCode::IntegrityError, std::format("invalid IPC frame length {}", n));
    }
    std::vector<u8> body(n);
    if (!read(body.data(), n)) {
        return makeError(ErrorCode::WorkerCrashed, "IPC channel closed mid-frame");
    }
    return decodeValue(body, frameCodec());
}

Result<> writeFrame(const WriteAllFn& write, const Value& message) {
    auto f = encodeFrame(message);
    if (!f) {
        return std::unexpected(f.error());
    }
    if (!write(f->data(), f->size())) {
        return makeError(ErrorCode::WorkerCrashed, "IPC channel closed");
    }
    return {};
}

Value errorToValue(const Error& e) {
    return Value::map({{Value("code"), Value(static_cast<u32>(e.code))},
                       {Value("message"), Value(e.message)},
                       {Value("file"), Value(e.location.file)},
                       {Value("line"), Value(e.location.line)},
                       {Value("backend"), Value(e.backend)}});
}

Error errorFromValue(const Value& v) {
    Error e;
    e.code = ErrorCode::BackendError;
    if (const Value* c = v.get("code")) {
        if (auto n = c->toUInt64(); n && *n <= 0xFFFF) {
            e.code = static_cast<ErrorCode>(*n);
        }
    }
    if (const Value* m = v.get("message"); m != nullptr && m->string() != nullptr) {
        e.message = *m->string();
    }
    if (const Value* f = v.get("file"); f != nullptr && f->string() != nullptr) {
        e.location.file = *f->string();
    }
    if (const Value* l = v.get("line")) {
        e.location.line = static_cast<u32>(l->toUInt64().value_or(0));
    }
    if (const Value* b = v.get("backend"); b != nullptr && b->string() != nullptr) {
        e.backend = *b->string();
    }
    return e;
}

} // namespace semantoryta::isolation
