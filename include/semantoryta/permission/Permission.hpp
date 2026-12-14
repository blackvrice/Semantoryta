#pragma once
// 권한 (Permission 모듈). docs/SECURITY.md 3장.
//
// 기본 정책은 Default Deny — PermissionSet 이 비어 있으면 아무것도 허락하지 않는다. 권한 이름은 점으로 나눈 낱말
// ("filesystem.read", "world.entity.write"). 허락 규칙은 정확한 이름 또는 접두 와일드카드 ("world.*" = world. 아래 전부,
// "*" = 전부 — Trusted 에만 권한다). 거부 규칙 (deny) 이 허락보다 앞선다.
//
// 검사 위치: 네이티브 함수 진입점 (Binding — 함수마다 required permission), 모듈 import, 리소스 경계 (파일 · 네트워크),
// 다른 컨텍스트 호출 (Runtime — 호출 체인의 권한 교집합). 스크립트 문법 검사 · 함수 숨기기만으로는 보안이 아니다.
//
// 스레드 안전: 값 타입 (읽기는 동시에 해도 된다).
//
//   PermissionSet p;  p.allow("world.entity.read");  p.allow("audio.*");  p.deny("audio.record");
//   p.allows("audio.play");     // true
//   p.allows("audio.record");   // false (deny 가 앞선다)
//   p.allows("network.connect");// false (Default Deny)

#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#include <semantoryta/core/Error.hpp>

namespace semantoryta {

// 잘 알려진 권한 이름 (애플리케이션이 더 만들 수 있다 — 이름 규칙만 지키면 된다)
namespace permissions {
inline constexpr std::string_view kFilesystemRead = "filesystem.read";
inline constexpr std::string_view kFilesystemWrite = "filesystem.write";
inline constexpr std::string_view kNetworkConnect = "network.connect";
inline constexpr std::string_view kNetworkListen = "network.listen";
inline constexpr std::string_view kWorldEntityRead = "world.entity.read";
inline constexpr std::string_view kWorldEntityWrite = "world.entity.write";
inline constexpr std::string_view kWorldEntityStructural = "world.entity.structural";
inline constexpr std::string_view kPhysicsQuery = "physics.query";
inline constexpr std::string_view kPhysicsModify = "physics.modify";
inline constexpr std::string_view kAudioPlay = "audio.play";
inline constexpr std::string_view kGraphicsDraw = "graphics.draw";
inline constexpr std::string_view kUiModify = "ui.modify";
inline constexpr std::string_view kUiDisplay = "ui.display";
inline constexpr std::string_view kInputRead = "input.read";
inline constexpr std::string_view kLog = "system.log";
inline constexpr std::string_view kTime = "system.time"; // 실제 시스템 시간 (결정적 모드에서는 거부)
inline constexpr std::string_view kRandom = "system.random";
inline constexpr std::string_view kEnvironment = "system.environment";
inline constexpr std::string_view kProcess = "system.process";
inline constexpr std::string_view kNativeFfi = "system.native_ffi";
inline constexpr std::string_view kDynamicLibrary = "system.dynamic_library";
inline constexpr std::string_view kBytecodeLoad = "system.bytecode_load"; // 바이너리 청크 · 바이트코드 직접 로드
inline constexpr std::string_view kDebug = "system.debug";
inline constexpr std::string_view kServerAuthority = "server.authority";  // 서버 권위 API (클라이언트 스크립트 금지)
inline constexpr std::string_view kContextCall = "context.call";          // 다른 컨텍스트의 함수 호출
inline constexpr std::string_view kEventPublish = "event.publish";
inline constexpr std::string_view kEventSubscribe = "event.subscribe";
} // namespace permissions

// 권한 이름이 규칙에 맞는가: 소문자 · 숫자 · '_' 의 낱말을 '.' 로 잇는다. 규칙 (allow/deny) 은 끝에 ".*" 또는 "*" 하나 허용
[[nodiscard]] bool isValidPermissionName(std::string_view name) noexcept;
[[nodiscard]] bool isValidPermissionRule(std::string_view rule) noexcept;

class PermissionSet {
public:
    PermissionSet() = default;

    // 규칙이 잘못되면 InvalidArgument
    Result<> allow(std::string_view rule);
    Result<> deny(std::string_view rule);
    // 여러 규칙을 한 번에 (하나라도 잘못되면 아무것도 바꾸지 않는다)
    static Result<PermissionSet> fromRules(std::initializer_list<std::string_view> allowRules,
                                           std::initializer_list<std::string_view> denyRules = {});
    // 모든 권한 (Trusted 컨텍스트 기본)
    [[nodiscard]] static PermissionSet all();

    [[nodiscard]] bool allows(std::string_view permission) const noexcept;
    // allows 가 아니면 PermissionDenied ("permission 'x' is required (context 'name')")
    [[nodiscard]] Result<> require(std::string_view permission, std::string_view who = {}) const;

    // 두 집합이 모두 허락하는 것만 허락하는 집합 (다른 컨텍스트 호출 — 권한 확대 방지)
    [[nodiscard]] PermissionSet intersect(const PermissionSet& other) const;
    // this 가 허락하는 모든 것을 other 도 허락하는가 (규칙 비교 — 보수적: 확신할 수 없으면 false)
    [[nodiscard]] bool isSubsetOf(const PermissionSet& other) const noexcept;

    [[nodiscard]] const std::vector<std::string>& allowRules() const noexcept { return m_allow; }
    [[nodiscard]] const std::vector<std::string>& denyRules() const noexcept { return m_deny; }
    [[nodiscard]] bool empty() const noexcept { return m_allow.empty(); }

private:
    // 교집합 결과는 "둘 다 허락" 을 직접 검사해야 정확하다 — 피연산자를 보관한다
    std::vector<std::string> m_allow;
    std::vector<std::string> m_deny;
    std::vector<PermissionSet> m_also; // 이 집합들도 모두 허락해야 한다 (intersect)
};

// 규칙 하나가 권한 이름 하나를 덮는가
[[nodiscard]] bool permissionRuleMatches(std::string_view rule, std::string_view permission) noexcept;

} // namespace semantoryta
