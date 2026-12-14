#pragma once
// 애플리케이션 수준 스크립트 패키지 (Package 모듈). docs/API.md "Package", docs/SECURITY.md 6장.
//
// 범위: 애플리케이션 (게임 · 도구) 이 싣는 스크립트 묶음 — 매니페스트 · 의존성 해석 · 잠금 파일 · 무결성 · 권한 선언 ·
// 호환성. 언어별 패키지 관리자 (Nova 의 nova.toml · lock, LuaRocks, npm) 를 대신하지 않는다 (Nova 패키지는 Nova 도구로).
//
// 보안 기본값:
//   - 설치 · 로드 스크립트 (install · postinstall · scripts 키) 가 있는 매니페스트는 거부한다 — 아무 코드도 자동 실행하지 않는다.
//   - files 에 SHA-256 을 적고 verifyIntegrity 로 확인한다 (목록 밖 파일 · 다른 해시 = IntegrityError).
//   - 권한은 "요청" 일 뿐이다 — 실제 권한은 호스트 정책과의 교집합 (grantedPermissions).
//   - 서명 검증: [계획] — 서명 알고리즘 (Ed25519 등) 구현이 Axiontela 에 없다. 지금은 잠금 파일의 매니페스트 해시 고정으로만
//     변조를 감지한다 (docs/SECURITY.md).
//
// 매니페스트 (semantoryta-package.json):
//   { "name": "quest-pack", "version": "1.2.0", "backend": "lua", "entry": "main.lua",
//     "sdk": ">=0.1.0 <0.2.0", "description": "...", "license": "MIT",
//     "dependencies": { "ui-kit": "^0.3.0" }, "optionalDependencies": { ... },
//     "permissions": ["world.entity.read"], "nativeModules": ["game"],
//     "files": { "main.lua": "<sha256 hex>", "lib/util.lua": "<sha256 hex>" } }

#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include <semantoryta/core/Error.hpp>
#include <semantoryta/permission/Permission.hpp>

namespace semantoryta::package {

inline constexpr std::string_view kManifestFileName = "semantoryta-package.json";
inline constexpr std::string_view kLockFileName = "semantoryta-lock.json";

struct Dependency {
    std::string name;
    std::string range; // SemVer 범위 ("^1.2.0", ">=1.0.0 <2.0.0")
    bool optional = false;
};

struct PackageManifest {
    std::string name;
    std::string version;
    std::string description;
    std::string license;
    std::string backend; // 실행할 백엔드 ("lua")
    std::string entry;   // 진입 스크립트 (패키지 안 가상 경로)
    std::string sdk;     // 요구하는 Semantoryta 버전 범위 (비면 아무 버전)
    std::vector<Dependency> dependencies;
    std::vector<std::string> permissions;   // 요청 권한
    std::vector<std::string> nativeModules; // 요청 네이티브 모듈
    std::map<std::string, std::string> files; // 가상 경로 → SHA-256 (소문자 hex)

    [[nodiscard]] static Result<PackageManifest> parse(std::string_view json);
    [[nodiscard]] static Result<PackageManifest> load(const std::filesystem::path& packageDir);
    [[nodiscard]] std::string toJson() const;
};

// 이름 · 버전 · 경로 · 권한 이름 · 의존성 범위 검사 (parse 가 부른다)
[[nodiscard]] Result<> validateManifest(const PackageManifest& m);
// 이 SDK 버전에서 쓸 수 있는가
[[nodiscard]] Result<> checkCompatibility(const PackageManifest& m, std::string_view sdkVersion);
// files 의 해시 확인 + 목록 밖 스크립트 파일 금지 (strict 이면 패키지 폴더의 모든 일반 파일이 목록에 있어야 한다)
[[nodiscard]] Result<> verifyIntegrity(const PackageManifest& m, const std::filesystem::path& packageDir, bool strict = true);
// 패키지 폴더의 파일로 files 를 채운다 (패키지 만들기 도구용 — 매니페스트 · 잠금 파일 자체는 빼고)
[[nodiscard]] Result<> computeFileHashes(PackageManifest& m, const std::filesystem::path& packageDir);
// 요청 권한 ∩ 호스트가 이 패키지에 허락하는 권한
[[nodiscard]] PermissionSet grantedPermissions(const PackageManifest& m, const PermissionSet& hostAllowed);
// 매니페스트 정규 JSON 의 SHA-256 (잠금 파일에 고정)
[[nodiscard]] std::string manifestDigest(const PackageManifest& m);

// --- 의존성 해석 (로컬 · 내장 패키지 색인) ---
struct ResolvedPackage {
    std::string name;
    std::string version;
    std::string digest; // manifestDigest
    std::filesystem::path location;
};

class PackageIndex {
public:
    void add(PackageManifest manifest, std::filesystem::path location = {});
    // packagesDir 아래 각 폴더의 매니페스트를 읽는다
    Result<usize> scan(const std::filesystem::path& packagesDir);
    [[nodiscard]] std::vector<const PackageManifest*> versionsOf(std::string_view name) const; // 높은 버전부터
    [[nodiscard]] const std::filesystem::path* locationOf(const PackageManifest* m) const;

private:
    struct Entry {
        PackageManifest manifest;
        std::filesystem::path location;
    };
    std::vector<Entry> m_entries;
};

// 범위를 만족하는 가장 높은 버전 (전이적으로). 충돌 · 없음 · 순환 = 오류. 결과는 이름 순
[[nodiscard]] Result<std::vector<ResolvedPackage>> resolveDependencies(const PackageManifest& root,
                                                                       const PackageIndex& index);

struct LockFile {
    std::vector<ResolvedPackage> packages;
    [[nodiscard]] static Result<LockFile> parse(std::string_view json);
    [[nodiscard]] std::string toJson() const;
    // 색인의 매니페스트가 잠금 파일의 버전 · 해시와 같은가 (다르면 IntegrityError)
    [[nodiscard]] Result<> verify(const PackageIndex& index) const;
};

} // namespace semantoryta::package
