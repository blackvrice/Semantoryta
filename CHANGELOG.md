# Changelog

## 미출시 (0.1.0 다음)

- SandboxScript 경계를 다시 그었다: 언어 · VM 은 Semantoryta 소유 (`semantoryta::sbs`, 공개 헤더 `<semantoryta/sbs/…>`,
  `Semantoryta::SandboxScriptLanguage`), 게임 API 표 데이터는 호스트가 `ApiProfile` 로 준다 (Sandbox 표는 이전 중 사본
  `Semantoryta::SandboxScriptProfile`, 옵션 `SEMANTORYTA_SBS_SANDBOX_PROFILE`). `vendor/` · `compat/` 는 없어졌다.
- `backends::sandboxscript::createBackend(const sbs::api::ApiProfile*)` — 프로필 인자 (기본 nullptr).
- SandboxScript: `interrupt()` · 벽시계 한도 (`wallTimeMs` → `ExecutionTimeout`), 디버거 연결 (`attachDebugger`).
  능력 `execution-interrupt` · `debugging` 이 켜졌다.
- 소비자 연결 도구 `cmake/SemantorytaDependency.cmake` (PACKAGE · SYSTEM · SOURCE — 잠금 파일 · SHA-256 · 캐시, 다른 SDK 와 같은 방식),
  패키지 `lib/cmake/Semantoryta/consumer/` 에 설치. 설정 파일이 `Semantoryta_AXIONTELA_VERSION` 을 알리고 그 Axiontela 판을 EXACT 로 찾는다.
- SandboxScript foundation: `Expected` 를 using 선언으로 (호스트의 같은 이름과 모호하지 않게), 쓰지 않는 `kLastErrorCode` 제거.
  사용자에게 보이는 글 세 곳을 Sandbox 90ca8a15 (언어 이름 GenesyraScript) 와 맞췄다.
- 진단 고치는 법 표 = 컴파일러 소스 시험을 Sandbox 에서 옮겨 왔다.

## 0.1.0 — 미출시

처음 버전. Windows x64 (MSVC 19.44) 에서만 빌드 · 시험함.

- Core: Value (원시 · 컨테이너 · 핸들 · 수학 형식), Type registry, Error/Diagnostic, PermissionSet (기본 거부), ResourceLimits,
  EventBus, JSON · SMV1 직렬화.
- Runtime: Backend 인터페이스 · 능력, Runtime · Context · ScriptInstance, 생명주기 (Sandbox 콜백 이름 대응), 바인딩
  (함수 · 클래스 · 열거형 · 상수 · 기본 인자 · 권한 · 스레드), 리플렉션 생성기 (TypeScript · Lua · Luau · Nova · C · JSON ·
  Markdown · IDE), 모듈 해석기, 패키지 매니페스트 · 의존성 해결 · 잠금 파일 · 무결성, 스케줄러 (고정 틱 · 지연 · 주기 · 시간 초과 ·
  취소 · 코루틴 · 이벤트 대기), 핫 리로드 (롤백 · 상태 이전), 디버거, 프로파일러, 바이트코드 캐시, 백엔드 플러그인 C ABI v1.
- Isolation: Worker 프로세스 (Windows Job Object + 제한 토큰 + Low IL; POSIX rlimit — 미검증).
- 백엔드: Lua 5.4.7, SandboxScript (Sandbox 에서 이전), Nova (CLI).
- C ABI (`semantoryta_c`), CLI (`semantoryta`), 예제 8 개, 시험 49 + C ABI, 벤치마크, 패키지 스크립트, CI 정의.
