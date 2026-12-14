# C++ API 개요

헤더는 `include/semantoryta/<모듈>/` — 각 헤더 첫머리의 주석이 계약 (스레드 · 소유권 · 오류) 이다. 오류는 `Result<T>`
(`std::expected<T, Error>`) — 예외를 쓰지 않는다 (바인딩된 C++ 함수의 예외는 `NativeBindingError` 로 바뀐다).

| 모듈 | 주 형식 |
|---|---|
| runtime | `Runtime` (백엔드 · 바인딩 · 컨텍스트 · 이벤트 · 스케줄러 · 프로파일러), `RuntimeConfig`, `Context`, `ContextConfig::{trusted,restricted}`, `ScriptInstance` |
| backend | `IScriptBackend`, `IBackendContext`, `IHostBridge`, `BackendCapabilities`, `Capability`, `ScriptSource`, `registerBuiltinBackends` |
| value · type | `Value`, `ValueType`, `FunctionRef`, `ObjectHandle`, `EntityHandle`, `Vector2/3/4`, `Quaternion`, `Matrix4`, `Transform`, `Color`, `TypeRegistry` |
| binding · reflection | `Runtime::registerModule(name)` → `ModuleBuilder::function/constant/enumeration/permission/version/doc`, `registerClass<T>(name, module)` → `constructor/method/property/staticMethod`; `FunctionOptions {params, defaults, doc, permission, deprecated, thread, since}`; `reflection::generate(format, registry)`, `checkGenerated` |
| permission · resource | `PermissionSet` (allow/deny/allows/require/intersect), `permissions::k*`, `ResourceLimits::restrictedDefaults()` |
| lifecycle | `LifecycleState`, `LifecycleEvent`, `LifecycleNames::{standard, sandbox}` |
| scheduler | `Scheduler::schedule(TaskFn, TaskOptions{delay, period, timeout, priority, token})`, `startCoroutine`, `attach/sleep/sleepUntilEvent/wake`, `CancellationToken` |
| event | `EventBus` (subscribe 우선순위 · 필터, publish 동기, enqueue 지연, 재진입 깊이 한도) |
| module · package | `ModuleResolver` (가상 경로, 루트, 허용 목록), `package::PackageManifest`, `resolveDependencies`, `LockFile`, `verifyIntegrity` |
| hot_reload | `HotReloader` (watch · poll · reload, 실패 시 롤백, `ReloadEvent`) |
| debugger · profiler | `DebugSession`, `IDebugListener`, `IDebugInspector`; `Profiler` (report, Chrome trace, folded stacks) |
| bytecode | `BytecodeCache` (메모리 + 디렉터리, SMBC 컨테이너 · 해시 · 버전 검사) |
| plugin | `loadBackendPlugin`, `wrapStaticPlugin` |
| isolation | `isolation::WorkerProcess`, `WorkerConfig`, `isolationSupport`, `requireIsolation` |
| serialization | `toJson`/`parseJson`, `encodeValue`/`decodeValue` (SMV1) |

## 바인딩 예

```cpp
runtime.registerModule("math")
    .function("add", [](float a, float b) { return a + b; }, {.params = {"a", "b"}, .doc = "a + b"})
    .function("clamp", clampValue, {.params = {"x", "lo", "hi"}, .defaults = {Value(0.0), Value(1.0)}});

runtime.registerClass<Vector3>("Vector3", "math")
    .constructor<float, float, float>()
    .property("x", &Vector3::x)
    .method("length", &Vector3::length);
```

Lua: `require("math").Vector3.new(1, 2, 3)`. SandboxScript: Sandbox 호스트 함수 표의 id (`ctx.read` 등) 가 모듈 `ctx` 의 함수로 간다.
스크립트 이벤트 (Lua): `semantoryta.subscribe(name, fn, priority)`, `semantoryta.publish(name, payload, deferred)`,
`semantoryta.unsubscribe(id)` — 권한 `event.subscribe` · `event.publish`.
