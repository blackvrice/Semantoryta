# Changelog

## 0.3.0 — 2026-12-22

- **메모리 관리 및 GC 강화**:
  - `CustomAllocator` 콜백 지원 (`ContextConfig::allocator` / `ContextPolicy::allocator`) 및 Lua 할당자 연동.
  - `GcPolicy` (`Auto`, `Incremental`, `Generational`, `Manual`) 및 점진적 GC 스텝(`Context::gcStep`), `MemoryStats` 확장(`deallocations`, `gcRuns`, `gcTimeNs`), `RuntimeStats` 전체 메모리/GC 집계(`totalHeapBytes`, `peakHeapBytes`, `totalAllocations`, `totalDeallocations`, `totalFailedAllocations`, `totalGcRuns`, `totalGcTimeNs`).
- **Runtime 및 Context 제어 확장**:
  - `ContextState` (`Created`, `Ready`, `Running`, `Paused`, `Closed`), `Context::pause()`, `Context::resumeExecution()`, `Context::reset()`(동일 설정 재사용), `Context::setCancellationToken()` 실행 취소 토큰 지원.
- **바이트코드 사전 검증 및 역어셈블러**:
  - `IScriptBackend::validateBytecode()` / `disassembleBytecode()`, `Context::dumpBytecode()` / `validateBytecode()` / `disassembleBytecode()`.
  - `Context::load()`에서 외부 바이트코드 로드 시 사전 검증을 강제 (손상, 잘못된 시그니처, 버전 불일치, 비정상 크기 차단).
  - Lua 5.4 바이트코드 헤더/청크 검증기 및 역어셈블 요약, SandboxScript `.sbc` Verifier/Disassembler 연동.
- **Native Binding 및 Hot Reload 개선**:
  - 수명 안전한 `std::span<const T>` 매개변수 바인딩 지원 (`ValueLike<T>`).
  - 모듈 내 중복 상수 및 클래스 내 중복 속성 등록 검출 (`BindingRegistry::validate()`).
  - `Context::clearModuleCache()` 및 `Context::reload()` 시 모듈 캐시 무효화.
- **성능 최적화 (Lua 백엔드)**:
  - `nativeTrampoline` 인자 8개 이하 스택 버퍼(`std::array<Value, 8>`) 적용으로 네이티브 호출 힙 할당 제거.
  - 호출 깊이 한도 검사에 `m_callDepth` O(1) 카운터 도입(한도 초과 시에만 `lua_getstack` 재동기화)으로 재귀/함수 호출 오버헤드 대폭 감소.
- **결정론적 실행 및 스냅샷**:
  - `Context::setDeterministicTime()` / `resetDeterministicState()` 및 Lua `semantoryta.time()` 호스트 제공 시각 지원.
  - `Context::saveSnapshot()` / `restoreSnapshot()` (SMV1 직렬화 기반 전역 상태·시드·시각 스냅샷, `Capability::StateSerialization` 활성화).
- **C ABI 확장 (v1 하위 호환 유지)**:
  - `semantoryta_version_numbers`, `semantoryta_context_get_memory_stats`, `semantoryta_context_get_execution_stats`, `semantoryta_context_collect_garbage`, `semantoryta_context_pause`, `semantoryta_context_resume`, `semantoryta_context_reset`, `semantoryta_backend_validate_bytecode` 추가, `semantoryta_runtime_statistics` 메모리/GC 집계 필드 확장 (`struct_size` 호환).
- **샘플 및 테스트 확장**:
  - 신규 샘플 5종(`class_binding`, `multiple_runtime`, `coroutine`, `deterministic_simulation`, `script_debugging`) 추가 (총 13개 예제).
  - v0.3.0 종합 단위/통합/스트레스/누수/Mock Backend 테스트(`test_v03_features.cpp`) 추가 (총 59개 doctest 케이스 + C ABI + 13개 예제, Release & Debug 100% 통과).

## 0.1.0 다음 (이전 커밋)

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
