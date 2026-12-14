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
| `script/lang`, `script/vm`, `script/api`, `script/sdk` | **이전함** — `backends/sandbox_ts/vendor/script` 에 원본 그대로 (수정 0 줄), `compat/foundation/*` shim 이 `sbx` foundation 타입을 Axiontela 로 잇는다 (Axiontela 의 ErrorCode 앞 12 개가 Sandbox 와 같다) |
| 어댑터 | `backends/sandbox_ts/src/SandboxScriptBackend.cpp` — 컴파일 · 검증 · 실행 · 함수 호출 · `defineSystem` 인스턴스 · 호스트 함수 → Semantoryta 네이티브 바인딩 · 트랩 → ErrorCode |
| `script/tools` (언어 서비스) | 이전 가능 — IDE 연동 모듈 (`tools/` 또는 별도 Integration) 후보. 아직 안 함 |
| `core/script/ScriptDebugSession` + `vm/Debug` | 이전 가능 — `IBackendContext::attachDebugger` 로 연결할 것. 아직 안 함 |

## 2. 중복되는 기능 (Sandbox ↔ Semantoryta)

- 오류 · 진단 구조 (Sandbox Diagnostic ↔ Semantoryta `Error`/`Diagnostic`) — 어댑터가 변환.
- 실행 한도 (연료 · 힙 · 깊이) — Semantoryta `ResourceLimits` 가 정책, VM 이 강제 (어댑터가 매핑).
- 선언 생성 (SdkGenerator ↔ `reflection::generate`) — 엔진 API 는 SdkGenerator, Semantoryta 바인딩은 생성기.
- 호스트 함수 디스패치 (HostApi ↔ BindingRegistry) — 어댑터가 `ctx.*`/`client.*` 를 네이티브 모듈 `ctx`/`client` 로 보낸다.
- 스크립트 시계 · 고정 틱 (ScriptClock ↔ Scheduler).

## 3. 개선이 필요한 아키텍처

- VM 에 **인터럽트가 없다** — 벽시계 한도 · 외부 중단이 불가 (연료만). 인터프리터 루프에 원자 플래그 확인이 필요.
- 호스트 함수 표가 엔진 (ECS 컴포넌트) 에 묶여 있다 — 언어 런타임과 게임 API 를 나눠야 한다 (Semantoryta: 바인딩 레지스트리).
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
| 언어 · VM (`script/lang`, `script/vm`) — 이전함 | 컴포넌트 스키마 · 엔진 컴포넌트 접근 (`EngineComponents`, `EngineComponentAccess`) |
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
스크립트 시험과 ScriptBench 가 같은 결과, (2) 디버거 연결 (`vm/Debug`), (3) Linux · macOS 패키지 검증, (4) Sandbox 라이선스
결정, (5) 결정론 시험 (같은 입력 → 같은 상태 해시) 이 Sandbox 와 일치.
