# SandboxScript — 출처와 Semantoryta 에서 바꾼 점

| 항목 | 값 |
|---|---|
| 출처 | `blackvrice/Sandbox` 저장소의 `script/lang`, `script/vm`, `script/api`, `script/sdk` |
| 커밋 | `a7f99b9be4ab5816587d49e983256f91af732fc5` (2026-12-07) |
| 범위 | `SandboxScript` 라이브러리 타깃의 파일. 언어 도구 (`script/tools` — 언어 서비스 · 서식 · 색인) 는 포함하지 않았다 |
| 라이선스 | Sandbox 저장소와 같은 작성자 (blackvrice) 의 코드. Sandbox 저장소에 LICENSE 파일이 없다 — 재배포 전에 작성자가 라이선스를 정해야 한다 |

## 경계 (0.1.0 이후 다시 그은 것)

Semantoryta 가 **언어** 를 갖고, Sandbox 가 **게임 API 데이터** 를 갖는다.

| 부분 | 주인 | 위치 |
|---|---|---|
| 언어 — 낱말 · 문법 · AST · 검사기 · 코드 생성 · 바이트코드 · 검증기 · 인터프리터 · 디버그 · SDK 선언 생성기 | Semantoryta | `include/semantoryta/sbs/{lang,vm,sdk}`, `src/sbs/` — 타깃 `Semantoryta::SandboxScriptLanguage` |
| ABI 스키마 — `AbiType`, `HostFunction`, `HostCapability`, `CallbackInfo`, `EngineComponentAccess`, `ComponentSchema`, 게임 이벤트 · 수학 내장 · Intrinsics 정의 | Semantoryta | `include/semantoryta/sbs/api/` |
| **표 데이터** — 어떤 호스트 함수 (`ctx.*` · `client.*`) · 불투명 타입 · 콜백 · 엔진 컴포넌트가 있는가 | **Sandbox** (이전 중) | `profiles/sandbox/SandboxProfile.cpp` — 타깃 `Semantoryta::SandboxScriptProfile`, 옵션 `SEMANTORYTA_SBS_SANDBOX_PROFILE` |
| 백엔드 어댑터 (`IScriptBackend`) | Semantoryta | `src/SandboxScriptBackend.cpp` — 타깃 `Semantoryta::BackendSandboxScript` |

호스트는 `semantoryta::sbs::api::setApiProfile(profile)` 로 표를 한 번 준다 (프로세스에 하나 — 바이트코드의 Host API
지문 · import 자리가 표에 묶이므로 첫 사용 뒤에는 바꿀 수 없다). 언어 코드는 예전 이름 (`api::kHostFunctions` …) 을 그대로
읽는다 — 이제 constexpr 배열이 아니라 활성 프로필을 보는 `TableView` 다. 프로필을 주지 않으면 빈 표다.

`profiles/sandbox` 는 Sandbox 가 Semantoryta 패키지로 옮길 때 Sandbox 저장소로 옮겨 가고 여기서 지운다. 그 전까지는 CLI ·
시험 · 예제가 Sandbox 스크립트를 그대로 컴파일하도록 여기 둔다 (`registerBuiltinBackends` 가 다른 프로필이 없으면 이것을 쓴다).

## 원본에서 바꾼 점

1. **네임스페이스 · 경로**: `sbx::script` → `semantoryta::sbs`, `#include "script/…"` → `<semantoryta/sbs/…>`,
   `SBX_ASSERT` → `SEMANTORYTA_SBS_ASSERT`. Sandbox 자신의 `sbx::` foundation 타입과 한 프로세스에서 부딪히지 않게 하려는 것
   (Sandbox 가 패키지 헤더와 자기 헤더를 같이 include 해도 된다).
2. **foundation**: `include/semantoryta/sbs/foundation/` 이 Axiontela 타입을 `semantoryta::sbs` 이름으로 잇는다 (원본
   Sandbox Foundation 과 같은 정의).
3. **표 데이터 분리**: 위 "경계". `findCallback` · `callbackCapabilities` · `isCallbackName` 은 constexpr 이 아니게 되었다.
4. **멈춤 · 벽시계**: `Trap::Interrupted`, `Interpreter::requestInterrupt()` (어느 스레드에서나), `setWallClockLimitMs()`,
   `abortFromHook()` (디버그 훅 안). 실행 루프는 `kInterruptCheckInterval` (1024) 명령마다 한 번 원자 변수 · 시계를 본다 —
   연료가 결정적이므로 같은 자리에서 본다. 멈춤 · 기한은 트랩일 뿐 결정적 실행의 결과 (성공한 호출의 값) 를 바꾸지 않는다.
5. **디버그 패치 되돌리기**: `CodePatches` 가 없어질 때 놓은 BRK 를 모두 원래 명령으로 되돌린다 (디버거를 떼도 모듈이
   그대로 돈다).

이 바꾼 점들은 Sandbox 원본에 다시 넣을 수 있다 (Sandbox 가 Semantoryta 패키지로 옮기면 필요 없다).
