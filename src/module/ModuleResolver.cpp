#include <semantoryta/module/ModuleResolver.hpp>

#include <format>
#include <fstream>
#include <system_error>

namespace semantoryta {

namespace fs = std::filesystem;

namespace {

std::unexpected<Error> bad(std::string msg) {
    return makeError(ErrorCode::ModuleResolutionError, std::move(msg));
}

// 경로가 base 안 (같거나 아래) 인가 — 둘 다 정규화된 절대 경로
bool isWithin(const fs::path& path, const fs::path& base) {
    auto p = path.begin();
    for (auto b = base.begin(); b != base.end(); ++b, ++p) {
        if (b->empty()) {
            continue; // 끝의 빈 요소 ("dir/")
        }
        if (p == path.end() || *p != *b) {
            return false;
        }
    }
    return true;
}

} // namespace

ModuleResolver::ModuleResolver(ModulePolicy policy) : m_policy(std::move(policy)) {
    for (const ModuleRoot& r : m_policy.roots) {
        std::error_code ec;
        fs::path c = fs::weakly_canonical(fs::absolute(r.directory, ec), ec);
        m_canonicalRoots.push_back(ec ? fs::path() : c);
    }
}

Result<std::string> ModuleResolver::normalize(std::string_view v) {
    if (v.empty()) {
        return bad("empty module path");
    }
    if (v.size() > 1024) {
        return bad("module path too long");
    }
    for (const char c : v) {
        if (c == '\0' || c == '\\' || c == ':' || static_cast<unsigned char>(c) < 0x20) {
            return bad(std::format("module path '{}' contains a forbidden character", v));
        }
    }
    if (v.front() == '/' || v.front() == '~') {
        return bad(std::format("module path '{}' must be relative to a module root (absolute host paths are not "
                               "allowed)",
                               v));
    }
    std::vector<std::string_view> parts;
    usize start = 0;
    while (start <= v.size()) {
        const usize end = v.find('/', start);
        const std::string_view part = v.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);
        if (part.empty() || part == ".") {
            // 건너뛴다
        } else if (part == "..") {
            if (parts.empty()) {
                return bad(std::format("module path '{}' escapes its root", v));
            }
            parts.pop_back();
        } else {
            parts.push_back(part);
        }
        if (end == std::string_view::npos) {
            break;
        }
        start = end + 1;
    }
    if (parts.empty()) {
        return bad(std::format("module path '{}' is empty after normalization", v));
    }
    std::string out;
    for (std::string_view p : parts) {
        if (!out.empty()) {
            out.push_back('/');
        }
        out += p;
    }
    return out;
}

std::string ModuleResolver::applyAlias(std::string_view spec) const {
    auto it = m_policy.aliases.find(std::string(spec));
    if (it != m_policy.aliases.end()) {
        return it->second;
    }
    // 접두 별칭 "@lib/x" → aliases["@lib"] + "/x"
    const usize slash = spec.find('/');
    if (slash != std::string_view::npos) {
        auto pit = m_policy.aliases.find(std::string(spec.substr(0, slash)));
        if (pit != m_policy.aliases.end()) {
            return pit->second + std::string(spec.substr(slash));
        }
    }
    return std::string(spec);
}

Result<std::string> ModuleResolver::toVirtual(std::string_view specifier, std::string_view importer) const {
    const std::string spec = applyAlias(specifier);
    if (spec.starts_with("./") || spec.starts_with("../")) {
        std::string base;
        const usize slash = importer.rfind('/');
        if (slash != std::string_view::npos) {
            base = std::string(importer.substr(0, slash + 1));
        }
        return normalize(base + spec);
    }
    return normalize(spec);
}

bool ModuleResolver::nativeAllowed(std::string_view name) const {
    for (const std::string& a : m_policy.nativeAllowlist) {
        if (a == "*" || a == name) {
            return true;
        }
    }
    return false;
}

Result<ModuleLocation> ModuleResolver::locateScript(std::string_view specifier, std::string_view importer) const {
    auto virt = toVirtual(specifier, importer);
    if (!virt) {
        return std::unexpected(virt.error());
    }
    std::vector<std::string> candidates;
    candidates.push_back(*virt);
    for (const std::string& ext : m_policy.extensions) {
        if (!virt->ends_with(ext)) {
            candidates.push_back(*virt + ext);
        }
    }
    for (const std::string& c : candidates) {
        if (m_policy.embedded.contains(c)) {
            return ModuleLocation{ModuleKind::Embedded, c, {}};
        }
    }
    for (usize r = 0; r < m_policy.roots.size(); ++r) {
        const ModuleRoot& root = m_policy.roots[r];
        const fs::path& croot = m_canonicalRoots[r];
        if (croot.empty()) {
            continue;
        }
        for (const std::string& c : candidates) {
            std::string_view rel = c;
            if (!root.virtualPrefix.empty()) {
                if (!(rel.starts_with(root.virtualPrefix) && rel.size() > root.virtualPrefix.size() &&
                      rel[root.virtualPrefix.size()] == '/')) {
                    continue;
                }
                rel.remove_prefix(root.virtualPrefix.size() + 1);
            }
            const fs::path host = croot / fs::path(std::u8string(rel.begin(), rel.end()));
            std::error_code ec;
            if (!fs::is_regular_file(host, ec)) {
                continue;
            }
            const fs::path real = fs::weakly_canonical(host, ec);
            if (ec || !isWithin(real, croot)) {
                return bad(std::format("module '{}' resolves outside its root (symbolic link?)", c));
            }
            return ModuleLocation{ModuleKind::File, c, real};
        }
    }
    return bad(std::format("module '{}' not found", specifier));
}

Result<std::string> ModuleResolver::readSource(const ModuleLocation& loc) const {
    if (loc.kind == ModuleKind::Embedded) {
        auto it = m_policy.embedded.find(loc.canonicalName);
        if (it == m_policy.embedded.end()) {
            return bad(std::format("embedded module '{}' disappeared", loc.canonicalName));
        }
        return it->second;
    }
    if (loc.kind != ModuleKind::File) {
        return bad("native modules have no source");
    }
    std::error_code ec;
    const auto size = fs::file_size(loc.hostPath, ec);
    if (ec) {
        return makeError(ErrorCode::IoError, std::format("cannot read module '{}'", loc.canonicalName));
    }
    if (size > m_policy.maxModuleBytes) {
        return makeError(ErrorCode::LimitExceeded,
                         std::format("module '{}' is larger than {} bytes", loc.canonicalName, m_policy.maxModuleBytes));
    }
    std::ifstream in(loc.hostPath, std::ios::binary);
    if (!in) {
        return makeError(ErrorCode::IoError, std::format("cannot open module '{}'", loc.canonicalName));
    }
    std::string text(static_cast<usize>(size), '\0');
    in.read(text.data(), static_cast<std::streamsize>(size));
    if (!in && !in.eof()) {
        return makeError(ErrorCode::IoError, std::format("cannot read module '{}'", loc.canonicalName));
    }
    text.resize(static_cast<usize>(in.gcount()));
    return text;
}

Result<std::string> ModuleResolver::virtualPathOf(const fs::path& hostFile) const {
    std::error_code ec;
    const fs::path real = fs::weakly_canonical(fs::absolute(hostFile, ec), ec);
    if (ec) {
        return bad("cannot resolve host path");
    }
    for (usize r = 0; r < m_policy.roots.size(); ++r) {
        const fs::path& croot = m_canonicalRoots[r];
        if (croot.empty() || !isWithin(real, croot)) {
            continue;
        }
        const fs::path rel = real.lexically_relative(croot);
        const std::u8string u = rel.generic_u8string();
        std::string s(u.begin(), u.end());
        if (!m_policy.roots[r].virtualPrefix.empty()) {
            s = m_policy.roots[r].virtualPrefix + "/" + s;
        }
        return normalize(s);
    }
    return bad("file is not inside any module root");
}

} // namespace semantoryta
