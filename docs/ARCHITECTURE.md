# Semantoryta 아키텍처

## 1. 원칙

- **언어를 만들지 않는다.** 실행은 검증된 엔진 (Lua), 기존 프로젝트의 런타임 (Sandbox 의 SandboxScript VM, Nova 컴파일러) 이
  한다. Semantoryta 는 그 위의 관리 계층이다 — 공통 바이트코드 · 공통 VM 은 없다 (만들 필요가 입증되지 않았다).
- **기본 거부.** 컨텍스트의 권한은 비어서 시작한다. 검사는 네이티브 진입점 (`IHostBridge::callNative`) · 모듈 해석 ·
  이벤트 · 교차 컨텍스트 호출 경계에서 한다. 함수를 숨기는 것에 기대지 않는다.
- **능력을 가정하지 않는다.** 백엔드마다 `BackendCapabilities` 를 밝히고, 런타임은 정책이 요구하는 능력이 없으면 컨텍스트를
  거부한다 (예: 명령 한도를 못 거는 백엔드는 Restricted 컨텍스트에 쓸 수 없다).
- **런타임 내부 객체를 넘기지 않는다.** 언어 사이로는 `Value` (복사 · copy-on-write) 와 검증되는 핸들 (`FunctionRef`,
  `ObjectHandle`, `EntityHandle`, `Handle`) 만 건넌다.
- **상위 SDK 에 의존하지 않는다.** 필수 의존성은 Axiontela 하나. 게임 · 그래픽 · 물리 SDK 연동은 상위 프로젝트가 바인딩
  (`registerModule`) 으로 붙인다.

## 2. 실행 단위

```
Runtime ─┬─ BackendRegistry (lua, sandboxscript, nova, 플러그인 …)
         ├─ BindingRegistry (네이티브 모듈 · 클래스 · 열거형 — 모든 백엔드가 공유, 첫 컨텍스트 생성 때 동결)
         ├─ EventBus · Scheduler · Profiler · ObjectRegistry · DiagnosticSink
         └─ Context (이름 · 백엔드 · 신뢰 수준 · 권한 · 한도 · 모듈 정책 · 실행 영역 Server/Client/Shared)
              ├─ IBackendContext (언어 상태 — Lua 의 lua_State 하나 등)
              ├─ Script (ScriptId — load 단위, 핫 리로드 때 새 id)
              ├─ Module cache (가상 경로 기준)
              └─ ScriptInstance (InstanceId — 생명주기 · 지역 상태 · 오류 상태)
                    └─ 실행 작업 (Scheduler Task · Coroutine)
```

- 한 컨텍스트의 오류 (문법 · 런타임 · 한도 초과) 는 그 호출의 `Result` 로 돌아오고 다른 컨텍스트 · 호스트로 번지지 않는다
  (`tests/unit/test_lua_runtime.cpp` "script errors stay in their context").
- **논리적 분리 ≠ 보안 격리.** 같은 프로세스의 컨텍스트는 같은 주소 공간을 쓴다. 신뢰되지 않은 코드의 강한 격리는
  `TrustLevel::Isolated` = Worker 프로세스 (`Semantoryta::Isolation`) 로만 — [SECURITY.md](SECURITY.md).

## 3. 모듈과 의존 방향

```
Axiontela (Base, Utility, Text, Diagnostics, Plugin, Serialization, Random)
   ↑
Semantoryta::Core        value · type · diagnostics · permission · resource · event · serialization(JSON, SMV1)
   ↑                ↖
Semantoryta::Runtime     Semantoryta::Isolation   (Worker 프로토콜 · Job Object / rlimit — Core 만 씀)
   backend · binding · reflection · module · package · lifecycle · runtime/context/instance ·
   scheduler(+coroutine, async) · hot_reload · debugger · profiler · bytecode · plugin
   ↑
Semantoryta::Backend{Lua, SandboxScript, Nova}   (각각 Runtime 에만 의존, 서로 모름)
   ↑
Semantoryta::BuiltinBackends   (켜진 백엔드를 등록하는 도우미)
   ↑
Semantoryta::FFI (semantoryta_c 공유 라이브러리)   tools: semantoryta CLI, semantoryta-worker
```

순환이 없다: 백엔드 → Runtime → Core → Axiontela 한 방향. 요구 명세의 모듈 이름과 실제 위치:

| 명세 모듈 | 위치 | 비고 |
|---|---|---|
| Core, Value, Type, Diagnostics, Permission, Resource, Event, Serialization | `Semantoryta::Core` | |
| Runtime, Backend, Context, Instance, Module, Compiler, Function, Object, Binding, Reflection, Lifecycle, Scheduler, Coroutine, Async, HotReload, Debugger, Profiler, Package, Plugin, Bytecode | `Semantoryta::Runtime` | Compiler · Function · Object 는 별도 라이브러리가 아니라 Backend 인터페이스 (`compile`, `FunctionRef`) · `ObjectRegistry` |
| Sandbox (실행 격리), Memory | Runtime (한도 · 할당 추적은 백엔드 할당자) + `Semantoryta::Isolation` | |
| FFI | `Semantoryta::FFI` | |

라이브러리를 30 개로 쪼개지 않은 까닭: 대부분 서로 강하게 엮여 있어 (Context ↔ Scheduler ↔ Lifecycle) 따로 링크할 실익이
없다. 실제로 따로 쓸 수 있는 경계 (Core · Runtime · Isolation · 백엔드 · FFI) 만 타깃이다.

## 4. 백엔드 인터페이스

`include/semantoryta/backend/Backend.hpp`:

- `IScriptBackend` — `info()`, `capabilities()`, `createContext(IHostBridge&)`
- `IBackendContext` — `load` (소스 · 바이트코드 → ScriptId, 컴파일 포함), `compile`, `execute`, `unload`, `findFunction`,
  `invoke`, `releaseFunction`, `getGlobal`/`setGlobal`, `createInstance`/`hasMethod`/`callMethod`, `createCoroutine`/
  `resumeCoroutine`, `interrupt`, `collectGarbage`, `memoryStats`, `executionStats`, `attachDebugger`
  (지원하지 않는 것은 `Unsupported` — 빈 성공을 돌려주지 않는다)
- `IHostBridge` — 백엔드가 호스트에 묻는 유일한 길: `policy()`, `callNative` (권한 · 스레드 · 인자 검사),
  `resolveModule` (경로 정책), `publishEvent`/`subscribeEvent`, `print`, `profiler()`
- 능력 (`Capability`): Interpreter, Bytecode, Jit, Aot, GarbageCollection, Coroutine, Async, Debugging, InstructionLimit,
  MemoryLimit, ExecutionInterrupt, StateSerialization, Deterministic, NativeBinding, ModuleImport, HotReload, Profiling,
  SourceCompile, ParallelContexts, Instances, ProcessIsolation, StackDepthLimit

외부 백엔드는 C ABI 플러그인 (`semantoryta_plugin.h`, ABI v1) 으로 — C++ 컴파일러 · STL ABI 와 무관. 플러그인은 신뢰된
코드로 취급한다 (호스트만 불러온다; 스크립트에서 불러오는 API 는 없다).

## 5. 스레드 모델

- `Runtime` 의 설정 (백엔드 · 바인딩 등록) 은 한 스레드에서, 첫 컨텍스트 생성 전에.
- 한 `Context` 는 한 번에 한 스레드 (백엔드의 Thread Affinity 를 지킨다). 서로 다른 컨텍스트는 백엔드가
  `ParallelContexts` 를 밝히면 다른 스레드에서 동시에 돌 수 있다 (Lua: 예, SandboxScript: 아직 시험 안 함 → 아니오).
- `interrupt()` 는 어느 스레드에서나 (원자 플래그).
- `ThreadAffinity::OwnerThread` 바인딩은 런타임을 만든 스레드에서만 불린다.

## 6. 값 (Value)

Null, Bool, Int8–64, UInt8–64, Float32/64, String (UTF-8 검증), Bytes, Array, Map (순서 있는 키), Function (`FunctionRef`),
Object (`ObjectHandle` — 세대 · 타입 검사), Handle, Enum, Custom, Vector2/3/4, Quaternion, Matrix4, Transform, Color,
EntityHandle, ResourceHandle. 정수 변환은 범위를 검사하고 (실패 = TypeError), 2^53 을 넘는 정수는 double 로 바꾸지 않는다.
직렬화: JSON (사람이 읽는 형식 — 표현 못 하는 형식은 오류) 과 SMV1 (이진, 모든 일반 형식 · 길이 검사 · 깊이 제한).
