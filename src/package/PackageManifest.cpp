#include <semantoryta/package/PackageManifest.hpp>

#include <algorithm>
#include <format>
#include <fstream>
#include <functional>
#include <set>
#include <sstream>

#include <axiontela/utility/SemVer.hpp>
#include <axiontela/utility/Sha256.hpp>

#include <semantoryta/module/ModuleResolver.hpp>
#include <semantoryta/serialization/Json.hpp>

namespace semantoryta::package {

namespace {

namespace ax = axiontela;

Error fromAx(const ax::Error& e, std::string_view what) {
    return Error{ErrorCode::InvalidArgument, std::format("{}: {}", what, e.message), {}, {}, {}};
}

Result<std::string> readFile(const std::filesystem::path& p, u64 maxBytes = 64ull << 20) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(p, ec);
    if (ec) {
        return makeError(ErrorCode::NotFound, std::format("cannot read '{}'", p.filename().string()));
    }
    if (size > maxBytes) {
        return makeError(ErrorCode::LimitExceeded, std::format("'{}' is too large", p.filename().string()));
    }
    std::ifstream in(p, std::ios::binary);
    if (!in) {
        return makeError(ErrorCode::IoError, std::format("cannot open '{}'", p.filename().string()));
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    return std::move(ss).str();
}

bool validName(std::string_view n) {
    if (n.empty() || n.size() > 64) {
        return false;
    }
    for (char c : n) {
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.')) {
            return false;
        }
    }
    return n.front() != '.' && n.front() != '-';
}

Result<std::string> stringField(const Value& obj, std::string_view key, bool required) {
    const Value* v = obj.get(key);
    if (v == nullptr || v->isNull()) {
        if (required) {
            return makeError(ErrorCode::InvalidArgument, std::format("manifest: missing \"{}\"", key));
        }
        return std::string();
    }
    const std::string* s = v->string();
    if (s == nullptr) {
        return makeError(ErrorCode::TypeError, std::format("manifest: \"{}\" must be a string", key));
    }
    return *s;
}

Result<std::vector<std::string>> stringList(const Value& obj, std::string_view key) {
    std::vector<std::string> out;
    const Value* v = obj.get(key);
    if (v == nullptr || v->isNull()) {
        return out;
    }
    const Value::Array* a = v->arrayItems();
    if (a == nullptr) {
        return makeError(ErrorCode::TypeError, std::format("manifest: \"{}\" must be an array of strings", key));
    }
    for (const Value& item : *a) {
        const std::string* s = item.string();
        if (s == nullptr) {
            return makeError(ErrorCode::TypeError, std::format("manifest: \"{}\" must contain strings", key));
        }
        out.push_back(*s);
    }
    return out;
}

Result<std::vector<std::pair<std::string, std::string>>> stringMap(const Value& obj, std::string_view key) {
    std::vector<std::pair<std::string, std::string>> out;
    const Value* v = obj.get(key);
    if (v == nullptr || v->isNull()) {
        return out;
    }
    const Value::Map* m = v->mapEntries();
    if (m == nullptr) {
        if (const Value::Array* a = v->arrayItems(); a != nullptr && a->empty()) {
            return out;
        }
        return makeError(ErrorCode::TypeError, std::format("manifest: \"{}\" must be an object", key));
    }
    for (const MapEntry& e : *m) {
        const std::string* k = e.key.string();
        const std::string* s = e.value.string();
        if (k == nullptr || s == nullptr) {
            return makeError(ErrorCode::TypeError, std::format("manifest: \"{}\" values must be strings", key));
        }
        out.emplace_back(*k, *s);
    }
    return out;
}

} // namespace

Result<PackageManifest> PackageManifest::parse(std::string_view json) {
    auto root = parseJson(json, JsonReadOptions{.maxDepth = 16, .maxBytes = 4u << 20});
    if (!root) {
        return std::unexpected(root.error());
    }
    if (!root->isMap()) {
        return makeError(ErrorCode::TypeError, "manifest must be a JSON object");
    }
    // 설치 · 실행 훅은 지원하지 않는다 (아무 코드도 자동 실행하지 않는다)
    for (std::string_view banned : {"scripts", "install", "preinstall", "postinstall", "prepare", "onLoad"}) {
        if (root->get(banned) != nullptr) {
            return makeError(ErrorCode::PermissionDenied,
                             std::format("manifest declares \"{}\": install/load hooks are not supported (no code runs "
                                         "automatically when a package is installed or loaded)",
                                         banned));
        }
    }
    PackageManifest m;
    auto set = [](std::string& dst, Result<std::string> r) -> Result<> {
        if (!r) {
            return std::unexpected(r.error());
        }
        dst = std::move(*r);
        return {};
    };
    for (auto r : {set(m.name, stringField(*root, "name", true)), set(m.version, stringField(*root, "version", true)),
                   set(m.description, stringField(*root, "description", false)),
                   set(m.license, stringField(*root, "license", false)),
                   set(m.backend, stringField(*root, "backend", false)),
                   set(m.entry, stringField(*root, "entry", false)), set(m.sdk, stringField(*root, "sdk", false))}) {
        if (!r) {
            return std::unexpected(r.error());
        }
    }
    auto perms = stringList(*root, "permissions");
    auto natives = stringList(*root, "nativeModules");
    auto deps = stringMap(*root, "dependencies");
    auto opt = stringMap(*root, "optionalDependencies");
    auto files = stringMap(*root, "files");
    for (const Result<>& r : {perms ? Result<>{} : Result<>(std::unexpected(perms.error())),
                              natives ? Result<>{} : Result<>(std::unexpected(natives.error())),
                              deps ? Result<>{} : Result<>(std::unexpected(deps.error())),
                              opt ? Result<>{} : Result<>(std::unexpected(opt.error())),
                              files ? Result<>{} : Result<>(std::unexpected(files.error()))}) {
        if (!r) {
            return std::unexpected(r.error());
        }
    }
    m.permissions = std::move(*perms);
    m.nativeModules = std::move(*natives);
    for (auto& [n, r] : *deps) {
        m.dependencies.push_back(Dependency{n, r, false});
    }
    for (auto& [n, r] : *opt) {
        m.dependencies.push_back(Dependency{n, r, true});
    }
    for (auto& [p, h] : *files) {
        m.files[p] = h;
    }
    if (auto r = validateManifest(m); !r) {
        return std::unexpected(r.error());
    }
    return m;
}

Result<PackageManifest> PackageManifest::load(const std::filesystem::path& packageDir) {
    auto text = readFile(packageDir / kManifestFileName, 4u << 20);
    if (!text) {
        return std::unexpected(text.error());
    }
    return parse(*text);
}

std::string PackageManifest::toJson() const {
    Value::Map deps;
    Value::Map opt;
    for (const Dependency& d : dependencies) {
        (d.optional ? opt : deps).push_back(MapEntry{Value(d.name), Value(d.range)});
    }
    Value::Array perms;
    for (const auto& p : permissions) {
        perms.push_back(Value(p));
    }
    Value::Array natives;
    for (const auto& n : nativeModules) {
        natives.push_back(Value(n));
    }
    Value::Map fs;
    for (const auto& [p, h] : files) {
        fs.push_back(MapEntry{Value(p), Value(h)});
    }
    Value::Map root{MapEntry{Value("name"), Value(name)}, MapEntry{Value("version"), Value(version)}};
    auto put = [&](const char* k, const std::string& v) {
        if (!v.empty()) {
            root.push_back(MapEntry{Value(k), Value(v)});
        }
    };
    put("description", description);
    put("license", license);
    put("backend", backend);
    put("entry", entry);
    put("sdk", sdk);
    root.push_back(MapEntry{Value("dependencies"), Value::map(std::move(deps))});
    if (!opt.empty()) {
        root.push_back(MapEntry{Value("optionalDependencies"), Value::map(std::move(opt))});
    }
    root.push_back(MapEntry{Value("permissions"), Value::array(std::move(perms))});
    root.push_back(MapEntry{Value("nativeModules"), Value::array(std::move(natives))});
    root.push_back(MapEntry{Value("files"), Value::map(std::move(fs))});
    return semantoryta::toJson(Value::map(std::move(root)), JsonWriteOptions{.pretty = true}).value_or("{}") + "\n";
}

Result<> validateManifest(const PackageManifest& m) {
    if (!validName(m.name)) {
        return makeError(ErrorCode::InvalidArgument,
                         std::format("invalid package name '{}' (lowercase letters, digits, '-', '_', '.'; max 64)", m.name));
    }
    if (auto v = ax::parseSemVer(m.version); !v) {
        return std::unexpected(fromAx(v.error(), std::format("package '{}' version", m.name)));
    }
    if (!m.sdk.empty()) {
        if (auto r = ax::parseVersionRange(m.sdk); !r) {
            return std::unexpected(fromAx(r.error(), "sdk range"));
        }
    }
    if (!m.entry.empty()) {
        if (auto n = ModuleResolver::normalize(m.entry); !n) {
            return std::unexpected(n.error());
        }
    }
    for (const Dependency& d : m.dependencies) {
        if (!validName(d.name)) {
            return makeError(ErrorCode::InvalidArgument, std::format("invalid dependency name '{}'", d.name));
        }
        if (d.name == m.name) {
            return makeError(ErrorCode::InvalidArgument, std::format("package '{}' depends on itself", m.name));
        }
        if (auto r = ax::parseVersionRange(d.range); !r) {
            return std::unexpected(fromAx(r.error(), std::format("dependency '{}' range", d.name)));
        }
    }
    for (const std::string& p : m.permissions) {
        if (!isValidPermissionName(p)) {
            return makeError(ErrorCode::InvalidArgument, std::format("invalid permission name '{}'", p));
        }
    }
    for (const auto& [path, hash] : m.files) {
        if (auto n = ModuleResolver::normalize(path); !n || *n != path) {
            return makeError(ErrorCode::InvalidArgument, std::format("invalid file path '{}' in manifest", path));
        }
        if (!ax::isSha256Hex(hash)) {
            return makeError(ErrorCode::InvalidArgument, std::format("file '{}': hash must be 64 lowercase hex digits", path));
        }
    }
    return {};
}

Result<> checkCompatibility(const PackageManifest& m, std::string_view sdkVersion) {
    if (m.sdk.empty()) {
        return {};
    }
    auto range = ax::parseVersionRange(m.sdk);
    auto v = ax::parseSemVer(sdkVersion);
    if (!range || !v) {
        return makeError(ErrorCode::InvalidArgument, "cannot parse SDK version or range");
    }
    if (!range->contains(*v)) {
        return makeError(ErrorCode::VersionMismatch, std::format("package '{}' requires Semantoryta {} (this is {})",
                                                                 m.name, m.sdk, sdkVersion));
    }
    return {};
}

Result<> verifyIntegrity(const PackageManifest& m, const std::filesystem::path& packageDir, bool strict) {
    std::error_code ec;
    const auto root = std::filesystem::weakly_canonical(packageDir, ec);
    if (ec) {
        return makeError(ErrorCode::NotFound, "package directory not found");
    }
    for (const auto& [path, hash] : m.files) {
        const auto file = root / std::filesystem::path(path);
        if (std::filesystem::is_symlink(file, ec)) {
            return makeError(ErrorCode::IntegrityError, std::format("'{}' is a symbolic link (not allowed in packages)", path));
        }
        auto text = readFile(file);
        if (!text) {
            return makeError(ErrorCode::IntegrityError, std::format("'{}' listed in manifest is missing", path));
        }
        const std::string actual = ax::toHex(ax::sha256(*text));
        if (actual != hash) {
            return makeError(ErrorCode::IntegrityError, std::format("'{}' hash mismatch (expected {}, got {})", path, hash,
                                                                    actual));
        }
    }
    if (strict) {
        for (auto it = std::filesystem::recursive_directory_iterator(root, ec);
             !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
            if (it->is_symlink(ec)) {
                return makeError(ErrorCode::IntegrityError,
                                 std::format("package contains a symbolic link: {}",
                                             std::filesystem::relative(it->path(), root, ec).generic_string()));
            }
            if (!it->is_regular_file(ec)) {
                continue;
            }
            const std::string rel = std::filesystem::relative(it->path(), root, ec).generic_string();
            if (rel == kManifestFileName || rel == kLockFileName) {
                continue;
            }
            if (!m.files.contains(rel)) {
                return makeError(ErrorCode::IntegrityError,
                                 std::format("file '{}' is not listed in the manifest (unlisted files are rejected)", rel));
            }
        }
    }
    return {};
}

Result<> computeFileHashes(PackageManifest& m, const std::filesystem::path& packageDir) {
    std::error_code ec;
    m.files.clear();
    for (auto it = std::filesystem::recursive_directory_iterator(packageDir, ec);
         !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
        if (!it->is_regular_file(ec) || it->is_symlink(ec)) {
            continue;
        }
        const std::string rel = std::filesystem::relative(it->path(), packageDir, ec).generic_string();
        if (rel == kManifestFileName || rel == kLockFileName) {
            continue;
        }
        auto text = readFile(it->path());
        if (!text) {
            return std::unexpected(text.error());
        }
        m.files[rel] = ax::toHex(ax::sha256(*text));
    }
    if (ec) {
        return makeError(ErrorCode::IoError, "cannot list package directory");
    }
    return {};
}

PermissionSet grantedPermissions(const PackageManifest& m, const PermissionSet& hostAllowed) {
    PermissionSet requested;
    for (const std::string& p : m.permissions) {
        (void)requested.allow(p);
    }
    return requested.intersect(hostAllowed);
}

std::string manifestDigest(const PackageManifest& m) {
    return ax::toHex(ax::sha256(m.toJson()));
}

// ---------------------------------------------------------------------------------------------------------------

void PackageIndex::add(PackageManifest manifest, std::filesystem::path location) {
    m_entries.push_back(Entry{std::move(manifest), std::move(location)});
}

Result<usize> PackageIndex::scan(const std::filesystem::path& packagesDir) {
    std::error_code ec;
    usize n = 0;
    for (auto it = std::filesystem::directory_iterator(packagesDir, ec);
         !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
        if (!it->is_directory(ec)) {
            continue;
        }
        if (!std::filesystem::exists(it->path() / kManifestFileName, ec)) {
            continue;
        }
        auto m = PackageManifest::load(it->path());
        if (!m) {
            Error e = m.error();
            e.message = std::format("{}: {}", it->path().filename().string(), e.message);
            return std::unexpected(std::move(e));
        }
        add(std::move(*m), it->path());
        ++n;
    }
    if (ec) {
        return makeError(ErrorCode::NotFound, "cannot list packages directory");
    }
    return n;
}

std::vector<const PackageManifest*> PackageIndex::versionsOf(std::string_view name) const {
    std::vector<const PackageManifest*> out;
    for (const Entry& e : m_entries) {
        if (e.manifest.name == name) {
            out.push_back(&e.manifest);
        }
    }
    std::sort(out.begin(), out.end(), [](const PackageManifest* a, const PackageManifest* b) {
        auto va = ax::parseSemVer(a->version);
        auto vb = ax::parseSemVer(b->version);
        return va && vb && ax::compareSemVer(*va, *vb) == std::strong_ordering::greater;
    });
    return out;
}

const std::filesystem::path* PackageIndex::locationOf(const PackageManifest* m) const {
    for (const Entry& e : m_entries) {
        if (&e.manifest == m) {
            return &e.location;
        }
    }
    return nullptr;
}

Result<std::vector<ResolvedPackage>> resolveDependencies(const PackageManifest& root, const PackageIndex& index) {
    std::map<std::string, const PackageManifest*> chosen;
    std::vector<std::string> stack; // 순환 감지
    std::function<Result<>(const PackageManifest&)> visit = [&](const PackageManifest& pkg) -> Result<> {
        stack.push_back(pkg.name);
        for (const Dependency& d : pkg.dependencies) {
            if (std::find(stack.begin(), stack.end(), d.name) != stack.end()) {
                std::string cycle;
                for (const auto& s : stack) {
                    cycle += s + " -> ";
                }
                return makeError(ErrorCode::ModuleResolutionError, std::format("dependency cycle: {}{}", cycle, d.name));
            }
            auto range = ax::parseVersionRange(d.range);
            if (!range) {
                return std::unexpected(fromAx(range.error(), d.name));
            }
            if (auto it = chosen.find(d.name); it != chosen.end()) {
                auto v = ax::parseSemVer(it->second->version);
                if (!v || !range->contains(*v)) {
                    return makeError(ErrorCode::VersionMismatch,
                                     std::format("version conflict: '{}' {} is already selected but '{}' needs {}", d.name,
                                                 it->second->version, pkg.name, d.range));
                }
                continue;
            }
            const PackageManifest* pick = nullptr;
            for (const PackageManifest* cand : index.versionsOf(d.name)) {
                auto v = ax::parseSemVer(cand->version);
                if (v && range->contains(*v)) {
                    pick = cand;
                    break;
                }
            }
            if (pick == nullptr) {
                if (d.optional) {
                    continue;
                }
                return makeError(ErrorCode::NotFound,
                                 std::format("no version of '{}' satisfies {} (needed by '{}')", d.name, d.range, pkg.name));
            }
            chosen[d.name] = pick;
            if (auto r = visit(*pick); !r) {
                return r;
            }
        }
        stack.pop_back();
        return {};
    };
    if (auto r = visit(root); !r) {
        return std::unexpected(r.error());
    }
    std::vector<ResolvedPackage> out;
    for (const auto& [name, m] : chosen) {
        const std::filesystem::path* loc = index.locationOf(m);
        out.push_back(ResolvedPackage{m->name, m->version, manifestDigest(*m), loc != nullptr ? *loc : std::filesystem::path{}});
    }
    return out;
}

Result<LockFile> LockFile::parse(std::string_view json) {
    auto root = parseJson(json, JsonReadOptions{.maxDepth = 8, .maxBytes = 8u << 20});
    if (!root) {
        return std::unexpected(root.error());
    }
    const Value* pk = root->get("packages");
    if (pk == nullptr || pk->arrayItems() == nullptr) {
        return makeError(ErrorCode::InvalidArgument, "lock file: missing \"packages\" array");
    }
    LockFile lf;
    for (const Value& e : *pk->arrayItems()) {
        ResolvedPackage p;
        auto n = stringField(e, "name", true);
        auto v = stringField(e, "version", true);
        auto d = stringField(e, "digest", true);
        if (!n || !v || !d) {
            return makeError(ErrorCode::InvalidArgument, "lock file: entries need name, version, digest");
        }
        p.name = *n;
        p.version = *v;
        p.digest = *d;
        if (!ax::isSha256Hex(p.digest)) {
            return makeError(ErrorCode::InvalidArgument, std::format("lock file: bad digest for '{}'", p.name));
        }
        lf.packages.push_back(std::move(p));
    }
    return lf;
}

std::string LockFile::toJson() const {
    Value::Array items;
    for (const ResolvedPackage& p : packages) {
        items.push_back(Value::map({{Value("name"), Value(p.name)},
                                    {Value("version"), Value(p.version)},
                                    {Value("digest"), Value(p.digest)}}));
    }
    return semantoryta::toJson(Value::map({{Value("lockVersion"), Value(1)}, {Value("packages"), Value::array(std::move(items))}}),
                               JsonWriteOptions{.pretty = true})
               .value_or("{}") +
           "\n";
}

Result<> LockFile::verify(const PackageIndex& index) const {
    for (const ResolvedPackage& p : packages) {
        bool found = false;
        for (const PackageManifest* m : index.versionsOf(p.name)) {
            if (m->version == p.version) {
                found = true;
                const std::string d = manifestDigest(*m);
                if (d != p.digest) {
                    return makeError(ErrorCode::IntegrityError,
                                     std::format("package '{}' {} does not match the lock file digest", p.name, p.version));
                }
            }
        }
        if (!found) {
            return makeError(ErrorCode::NotFound, std::format("locked package '{}' {} is not available", p.name, p.version));
        }
    }
    return {};
}

} // namespace semantoryta::package
