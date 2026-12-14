#include <semantoryta/bytecode/BytecodeCache.hpp>

#include <format>
#include <fstream>
#include <sstream>

#include <axiontela/serialization/ByteStream.hpp>
#include <axiontela/utility/Sha256.hpp>

#include <semantoryta/core/BuildInfo.hpp>

namespace semantoryta {

namespace {
constexpr std::string_view kMagic = "SMBC";
constexpr u8 kFormat = 1;
constexpr usize kMaxBlob = usize{256} << 20;
} // namespace

BytecodeCache::BytecodeCache(std::filesystem::path directory) : m_dir(std::move(directory)) {}

std::string BytecodeCache::sourceHash(std::string_view source) {
    return axiontela::toHex(axiontela::sha256(source));
}

std::string BytecodeCache::memoryKey(const BytecodeKey& k) {
    return std::format("{}|{}|{}|{}", k.backend, k.backendVersion, k.sourceHash, k.stripped ? 1 : 0);
}

std::filesystem::path BytecodeCache::pathFor(const BytecodeKey& k) const {
    const std::string name = axiontela::toHex(axiontela::sha256(memoryKey(k))).substr(0, 32) + ".smbc";
    return m_dir / k.backend / name;
}

std::string BytecodeCache::encode(const BytecodeKey& key, std::string_view payload) {
    std::vector<u8> b;
    axiontela::ByteWriter w(b);
    w.bytes(kMagic.data(), kMagic.size());
    w.u8v(kFormat);
    w.string(key.backend);
    w.string(key.backendVersion);
    w.string(buildInfo().version);
    w.string(key.sourceHash);
    w.string(axiontela::toHex(axiontela::sha256(payload)));
    w.u8v(key.stripped ? 1 : 0);
    w.varU(payload.size());
    w.bytes(payload.data(), payload.size());
    return std::string(reinterpret_cast<const char*>(b.data()), b.size());
}

Result<BytecodeEntry> BytecodeCache::decode(std::string_view blob) {
    if (blob.size() > kMaxBlob) {
        return makeError(ErrorCode::LimitExceeded, "bytecode blob too large");
    }
    axiontela::ByteReader r(std::span<const u8>(reinterpret_cast<const u8*>(blob.data()), blob.size()));
    const u8* magic = r.take(kMagic.size());
    if (magic == nullptr || std::string_view(reinterpret_cast<const char*>(magic), kMagic.size()) != kMagic) {
        return makeError(ErrorCode::IntegrityError, "not a Semantoryta bytecode blob (bad magic)");
    }
    if (r.u8v() != kFormat) {
        return makeError(ErrorCode::VersionMismatch, "unsupported bytecode container version");
    }
    BytecodeEntry e;
    e.key.backend = std::string(r.string());
    e.key.backendVersion = std::string(r.string());
    e.sdkVersion = std::string(r.string());
    e.key.sourceHash = std::string(r.string());
    const std::string payloadHash(r.string());
    e.key.stripped = r.u8v() != 0;
    const u64 n = r.varU();
    if (r.error() || n > r.remaining()) {
        return makeError(ErrorCode::IntegrityError, "truncated bytecode blob");
    }
    const u8* body = r.take(static_cast<usize>(n));
    if (body == nullptr || r.error() || !r.atEnd()) {
        return makeError(ErrorCode::IntegrityError, "malformed bytecode blob");
    }
    e.payload.assign(reinterpret_cast<const char*>(body), static_cast<usize>(n));
    if (axiontela::toHex(axiontela::sha256(e.payload)) != payloadHash) {
        return makeError(ErrorCode::IntegrityError, "bytecode payload hash mismatch (corrupted)");
    }
    return e;
}

Result<std::string> BytecodeCache::get(const BytecodeKey& key) {
    const std::string mk = memoryKey(key);
    if (auto it = m_memory.find(mk); it != m_memory.end()) {
        ++m_stats.hits;
        return it->second;
    }
    if (m_dir.empty()) {
        ++m_stats.misses;
        return makeError(ErrorCode::NotFound, "not cached");
    }
    const auto p = pathFor(key);
    std::ifstream in(p, std::ios::binary);
    if (!in) {
        ++m_stats.misses;
        return makeError(ErrorCode::NotFound, "not cached");
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    in.close();
    auto e = decode(ss.str());
    const bool match = e && e->key.backend == key.backend && e->key.backendVersion == key.backendVersion &&
                       e->key.sourceHash == key.sourceHash && e->key.stripped == key.stripped &&
                       e->sdkVersion == buildInfo().version;
    if (!match) {
        ++m_stats.rejected;
        std::error_code ec;
        std::filesystem::remove(p, ec);
        if (!e) {
            return std::unexpected(e.error());
        }
        return makeError(ErrorCode::VersionMismatch, "cached bytecode was built for a different engine/SDK/source");
    }
    ++m_stats.hits;
    m_memory[mk] = e->payload;
    return std::move(e->payload);
}

Result<> BytecodeCache::put(const BytecodeKey& key, std::string_view payload) {
    if (key.backend.empty() || key.sourceHash.size() != 64) {
        return makeError(ErrorCode::InvalidArgument, "bytecode key needs a backend name and a SHA-256 source hash");
    }
    m_memory[memoryKey(key)] = std::string(payload);
    ++m_stats.stores;
    if (m_dir.empty()) {
        return {};
    }
    const auto p = pathFor(key);
    std::error_code ec;
    std::filesystem::create_directories(p.parent_path(), ec);
    const auto tmp = p.string() + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            return makeError(ErrorCode::IoError, "cannot write bytecode cache");
        }
        const std::string blob = encode(key, payload);
        out.write(blob.data(), static_cast<std::streamsize>(blob.size()));
        if (!out) {
            return makeError(ErrorCode::IoError, "cannot write bytecode cache");
        }
    }
    std::filesystem::rename(tmp, p, ec); // 원자적 교체 (같은 볼륨)
    if (ec) {
        std::filesystem::remove(tmp, ec);
        return makeError(ErrorCode::IoError, "cannot commit bytecode cache file");
    }
    return {};
}

void BytecodeCache::clear() {
    m_memory.clear();
    if (!m_dir.empty()) {
        std::error_code ec;
        std::filesystem::remove_all(m_dir, ec);
    }
}

} // namespace semantoryta
