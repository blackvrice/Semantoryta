#pragma once
// 모듈 해석 (Module 모듈). docs/API.md "Module", docs/SECURITY.md 5장.
//
// 공통 해석 정책 — 언어의 import 문법 (Lua require("a.b"), TS import "./x") 은 백엔드가 지정자 문자열로 바꿔 넘긴다.
//
//   1. 별칭 (aliases): "util" → "lib/util"
//   2. 네이티브 모듈: 등록된 이름이고 허락 목록 (nativeAllowlist) 에 있으면 — 모듈의 import 권한도 검사
//   3. 내장 (embedded) 모듈: 가상 경로 → 원문 (패키지에 묶인 스크립트 · 시험)
//   4. 스크립트 파일: 상대 ("./x", "../x" — importer 기준) · 절대 (가상 뿌리 기준). 가상 경로를 정규화하고 허락된 뿌리
//      (roots) 안에서만 찾는다: 절대 호스트 경로 · 드라이브 문자 · '\' · NUL · 뿌리를 벗어나는 ".." 는 거부. 파일을 찾은 뒤
//      실제 경로 (심볼릭 링크를 푼 것) 가 뿌리 안인지 다시 본다 — 다른 프로젝트의 파일을 읽지 못한다.
//
// 스레드 안전: 설정 뒤 resolve 는 동시에 해도 된다 (파일 읽기만).

#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <semantoryta/core/Error.hpp>

namespace semantoryta {

struct ModuleRoot {
    std::string virtualPrefix;       // "" = 가상 뿌리 그 자체, "lib" = lib/ 아래
    std::filesystem::path directory; // 호스트 폴더
};

struct ModulePolicy {
    std::vector<ModuleRoot> roots;
    std::vector<std::string> nativeAllowlist; // "*" = 모두 (Trusted 에만 — Runtime 이 검사)
    std::unordered_map<std::string, std::string> aliases;
    std::unordered_map<std::string, std::string> embedded; // 가상 경로 ("lib/util.lua") → 원문
    std::vector<std::string> extensions;                    // 시도할 확장자 (".lua") — 비면 백엔드의 것
    usize maxModuleBytes = usize{4} << 20;
};

enum class ModuleKind : u8 { Native, Embedded, File };

struct ModuleLocation {
    ModuleKind kind = ModuleKind::File;
    std::string canonicalName;     // 가상 경로 (확장자 포함) · 네이티브 모듈 이름
    std::filesystem::path hostPath; // File 만
};

class ModuleResolver {
public:
    explicit ModuleResolver(ModulePolicy policy);

    // 가상 경로 정규화: "a/./b/../c.lua" → "a/c.lua". 뿌리를 벗어나면 · 절대 경로면 ModuleResolutionError
    [[nodiscard]] static Result<std::string> normalize(std::string_view virtualPath);
    // importer (가상 경로) 기준 지정자를 가상 경로로 — 별칭 적용, 상대 경로 풀기
    [[nodiscard]] Result<std::string> toVirtual(std::string_view specifier, std::string_view importer) const;
    // 지정자 → 위치 (네이티브 여부는 isNative 콜백이 판단 — 레지스트리를 모르게)
    template <class IsNative>
    [[nodiscard]] Result<ModuleLocation> locate(std::string_view specifier, std::string_view importer,
                                                IsNative&& isNative) const {
        const std::string spec = applyAlias(specifier);
        if (isNative(spec)) {
            if (!nativeAllowed(spec)) {
                return makeError(ErrorCode::PermissionDenied,
                                 "native module '" + spec + "' is not in this context's module allowlist");
            }
            return ModuleLocation{ModuleKind::Native, spec, {}};
        }
        return locateScript(spec, importer);
    }
    [[nodiscard]] Result<ModuleLocation> locateScript(std::string_view specifier, std::string_view importer) const;
    [[nodiscard]] Result<std::string> readSource(const ModuleLocation& loc) const;
    [[nodiscard]] bool nativeAllowed(std::string_view name) const;
    [[nodiscard]] const ModulePolicy& policy() const noexcept { return m_policy; }

    // 호스트 파일이 허락된 뿌리 안에 있으면 그 가상 경로 (핫 리로드 · 진단). 아니면 ModuleResolutionError
    [[nodiscard]] Result<std::string> virtualPathOf(const std::filesystem::path& hostFile) const;

private:
    [[nodiscard]] std::string applyAlias(std::string_view spec) const;

    ModulePolicy m_policy;
    std::vector<std::filesystem::path> m_canonicalRoots;
};

} // namespace semantoryta
