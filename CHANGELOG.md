# Changelog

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
