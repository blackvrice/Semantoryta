# Sandbox 스크립트 시스템 분석과 이전 계획

분석 대상: blackvrice/Sandbox, 커밋 a7f99b9be4ab5816587d49e983256f91af732fc5. **Sandbox 저장소는 고치지 않았다** — 기존 스크립트
시스템을 지우는 일은 이 문서 §6 의 조건이 채워진 뒤 따로 하는 Migration 작업이다.

## 0. Sandbox 의 구조 (실제 파일)

| 층 | 파일 | 하는 일 |
|---|---|---|
| 언어 (`script/lang`) | Lexer · Token · Parser · Ast · Checker · Types · Codegen · Diagnostic · DiagnosticHelp | TypeScript 부분 집합 (정적 타입 `i32` · `number` · 배열 · 구조체, `import`/`export`, `defineSystem`) → 바이트코드, 규칙 코드 (S401 …) 진단 |
| VM (`script/vm`) | Bytecode · Verifier · Interpreter · ScriptExecutor · ExecutorKind · Intrinsics · Numbers · Debug | 바이트코드 형식 · 검증기 · 슬롯 인터프리터 (연료 · 힙 아레나 · 깊이 한도, 트랩), 디버그 훅 |
| API (`script/api`) | Callbacks · HostApi · ComponentSchema · EngineComponents · MathBuiltins · SystemEvents | 콜백 표 (이름 · 서버/클라이언트 · 능력 마스크 · 도입 버전), 호스트 함수 표 (`ctx.*`, `client.*`), 컴포넌트 스키마 |
| SDK (`script/sdk`) | SdkGenerator | 스크립트용 선언 (`.d.ts` 류) 생성 |
| 도구 (`script/tools`) | Formatter · LanguageService · LanguageIndex · MemberCatalog · ProgramCache | 에디터 언어 서비스 (완성 · 진단 · 서식), 프로그램 캐시 |
| 엔진 통합 (`core/script`) | ScriptHost · ClientScriptHost · ClientScriptSystems · ScriptSystemAdapter · ScriptComponents · EngineComponentAccess · ScriptDebugSession · ScriptClock · ScriptValues | 시뮬레이션 (서버 틱) · 클라이언트 표현 계층 실행, ECS 컴포넌트 읽기/쓰기, 디버그 세션 |
| 사용처 | core/simulation (SimulationScripts · Triggers · Contacts · World), apps/server, apps/client (presentation · ui · NetworkSession), core/content (ContentLoader · ScriptPrograms), core/persist (WorldSave), editor/gui (ContentPanel · DebuggerPanel), bench/ScriptBench | |

콜백 (Callbacks.hpp): 서버 — `onStart`, `onStop`, `onTick` (고정 틱), `onEvent`, `onMigrate`, `onPrePhysics`;
클라이언트 — `onStart`, `onStop`, `onUpdate`, `onLateUpdate`, `onRender`, `onAction`, `onEvent` (`onTick` 은 Planned).

## 1. Semantoryta 로 이전한 · 이전할 수 있는 코드

| 코드 | 상태 |
|---|---|
| `script/lang`, `script/vm`, `script/sdk`, `script/api` 의 스키마 | **이전함 (Semantoryta 소유)** — `backends/sandbox_ts/{include/semantoryta/sbs,src/sbs}`, 네임스페이스 `semantoryta::sbs`, 타깃 `Semantoryta::SandboxScriptLanguage` (공개 헤더로 설치). 바꾼 점은 `backends/sandbox_ts/PROVENANCE.md` |
| `script/api` 의 표 데이터 (`kHostFunctions` · `kOpaqueTypes` · `kCallbacks` · `kEngineComponents`) | **Sandbox 소유 — 이전 중 사본** `backends/sandbox_ts/profiles/sandbox` (`Semantoryta::SandboxScriptProfile`). Sandbox 가 `setApiProfile` / `createBackend(&profile)` 로 자기 표를 준다 |
| 어댑터 | `backends/sandbox_ts/src/SandboxScriptBackend.cpp` — 컴파일 · 검증 · 실행 · 함수 호출 · `defineSystem` 인스턴스 · 호스트 함수 → Semantoryta 네이티브 바인딩 · 트랩 → ErrorCode |
| `script/tools` (언어 서비스) | 이전 가능 — IDE 연동 모듈 (`tools/` 또는 별도 Integration) 후보. 아직 안 함 |
| `vm/Debug` | **연결함** — `attachDebugger` (줄 · 조건 · 도달 수 중단점, logpoint, 단계, 지역, 감시 식, Stop). `core/script/ScriptDebugSession` (에디터 쪽) 은 Sandbox 에 남는다 |

## 2. 중복되는 기능 (Sandbox ↔ Semantoryta)

- 오류 · 진단 구조 (Sandbox Diagnostic ↔ Semantoryta `Error`/`Diagnostic`) — 어댑터가 변환.
- 실행 한도 (연료 · 힙 · 깊이) — Semantoryta `ResourceLimits` 가 정책, VM 이 강제 (어댑터가 매핑).
- 선언 생성 (SdkGenerator ↔ `reflection::generate`) — 엔진 API 는 SdkGenerator, Semantoryta 바인딩은 생성기.
- 호스트 함수 디스패치 (HostApi ↔ BindingRegistry) — 어댑터가 `ctx.*`/`client.*` 를 네이티브 모듈 `ctx`/`client` 로 보낸다.
- 스크립트 시계 · 고정 틱 (ScriptClock ↔ Scheduler).

## 3. 개선이 필요한 아키텍처

- ~~VM 에 인터럽트가 없다~~ → Semantoryta 사본에 넣었다 (`Trap::Interrupted`, 1024 명령마다 원자 변수 · 시계 확인).
- ~~호스트 함수 표가 언어에 컴파일 때 묶여 있다~~ → 표 데이터를 `ApiProfile` 로 떼었다. 남은 것: 검사기 · 코드 생성이 아직
  `ctx` · `client` 같은 Sandbox 의 주인 타입 (`AbiType::ServerContext` …) 과 `EngineComponentAccess` 스키마를 안다 — 다른
  게임이 쓰려면 같은 스키마로 자기 표를 만든다 (스키마 자체의 일반화는 0.4 의 바인딩 메타데이터와 같이).
- 권한이 콜백별 능력 마스크뿐 — 컨텍스트 (플레이어 · Room) 별 권한이 없다. Semantoryta 는 두 검사를 모두 건다.
- 실행 영역 (서버/클라이언트) 이 콜백 표에만 — Semantoryta `ExecutionDomain` 으로 컨텍스트 수준에서도 검사.
- 프로세스 격리 없음 — 신뢰되지 않은 콘텐츠에는 Semantoryta Worker 가 필요.

## 4. Nova 와 겹치는 기능

Lexer · Parser · AST · 타입 검사 · 코드 생성은 Nova 와 같은 종류의 일이다. 그러나 대상 언어가 다르고 (TS 부분 집합 ↔ Nova),
Sandbox 콘텐츠가 이미 이 언어로 쓰였으므로 **지금은 둘 다 유지**한다. 장기적으로 Sandbox 제한형 TS 를 Nova 의 프런트엔드로
옮기는 일은 Nova 프로젝트의 결정이다 (Semantoryta 는 어느 쪽이든 백엔드로 붙인다).

## 5. 독립 SDK 로 분리 / Sandbox 에 남길 것

| 분리 (Semantoryta) | Sandbox 에 유지 (게임 전용) |
|---|---|
| 언어 · VM · 디버그 (`script/lang`, `script/vm`) · ABI 스키마 — 이전함 | **API 표 데이터** (호스트 함수 · 콜백 · 엔진 컴포넌트 목록) — `ApiProfile` 로 준다, 엔진 바인딩 (`core/script/EngineComponentAccess`) |
| 생명주기 · 스케줄 · 한도 · 권한 · 핫 리로드 · 디버거 인터페이스 | 시뮬레이션 단계 연결 (`SimulationScripts`, 트리거 · 접촉 이벤트) |
| 바인딩 · 선언 생성 · 진단 형식 | 클라이언트 표현 (`ScriptDraws`, GUI), 네트워크 (`NetworkSession`) |
| 언어 서비스 (`script/tools`) — 후보 | 월드 저장 (`WorldSave`) 의 스크립트 상태 형식, 에디터 패널 UI |

## 6. 기존 스크립트 호환 방법과 Migration 조건

- 소스 호환: 같은 컴파일러를 쓰므로 기존 `.ts` 가 그대로 컴파일된다 (`defineSystem({ id, onStart(ctx), onTick(ctx), onEvent(ctx, e) })`).
- 콜백 이름: `LifecycleNames::sandbox()` — `onStart` → Start, `onTick` → FixedUpdate, `onUpdate` → Update, `onLateUpdate` → LateUpdate, `onEvent` → Event, `onAction` → Action, `onRender` → Render, `onStop` → Stop, `onMigrate` → Restore. `onPrePhysics` 는 대응이 없다 (호스트가 `call` 로 부른다).
- 호스트 API: `ctx.read`/`ctx.write`/`ctx.emit` 등은 Sandbox 가 네이티브 모듈 `ctx` 로 등록한다 (함수 이름 = Sandbox 표의 id).
  권한 · 실행 영역은 Semantoryta 가 추가로 검사한다. 시험: `tests/unit/test_sandboxscript.cpp`.
- 바이트코드: Sandbox 검증기를 그대로 쓴다 (Trusted 컨텍스트만 바이트코드를 불러온다).

Sandbox 의 기존 시스템을 지우기 전 조건: (1) `core/script` 를 Semantoryta 어댑터 위로 옮긴 브랜치에서 Sandbox 의 시뮬레이션 ·
스크립트 시험과 ScriptBench 가 같은 결과, (2) ~~디버거 연결~~ (완료 — 에디터 DebuggerPanel 쪽 연결은 Sandbox 작업),
(3) Linux · macOS 패키지 검증, (4) Sandbox 라이선스 결정, (5) 결정론 시험 (같은 입력 → 같은 상태 해시) 이 Sandbox 와 일치,
(6) `script/tools` (언어 서비스 · 서식 · ProgramCache) 를 어디에 둘지 결정 — 아직 이전하지 않았다.

### Sandbox 쪽 전환 상태 (2026-12-15)

Sandbox 브랜치 `feature/semantoryta-integration` (worktree `E:/source/Sandbox-semantoryta`, origin/master 90ca8a15 에서) 에서 전환했다 —
**커밋 · 푸시하지 않았다.** `script/{lang,vm,api,sdk}` 삭제, 표 데이터는 `script/profile/GenesyraApiProfile.cpp` (정적 초기화로 등록),
`script/GenesyraScript.hpp` 의 using-directive 로 `sbx::script::…` 이름 그대로, include 61 개 파일, `semantoryta.lock.json` (릴리스 전이라
`file://` 로컬 패키지) · `cmake/SemantorytaDependency.cmake`, Sandbox ADR-0300 · 15-BUILD 5.9 · 17-SOURCE-MAP. 결과는 Sandbox 의 ADR-0300 ·
DEVELOPMENT_LOG.

### Sandbox 쪽 전환 순서 (경계를 다시 그은 뒤)

1. `profiles/sandbox/SandboxProfile.cpp` 를 Sandbox 로 옮긴다 (Sandbox 의 `script/api` 표 데이터가 원본 — 둘 중 하나만 남긴다).
2. Sandbox 의 `#include "script/{lang,vm,api,sdk}/…"` → `<semantoryta/sbs/…>`, `sbx::script::` → `semantoryta::sbs::`
   (기계적 치환 — 바깥 사용처 27 곳). Sandbox 자신의 `sbx::` foundation 과는 이름이 겹치지 않는다.
3. 시작할 때 `semantoryta::sbs::api::setApiProfile(sandboxProfile)` 을 한 번 부른다 (첫 컴파일 전에).
4. Semantoryta 를 `SEMANTORYTA_SBS_SANDBOX_PROFILE=OFF` 로 만든 패키지에 링크하고 위 (1)–(6) 을 확인한 뒤 `script/{lang,vm,sdk}` 와
   `script/api` 의 스키마 파일을 지운다.
