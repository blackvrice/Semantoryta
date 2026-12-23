# Semantoryta v0.1.0 → v0.3.0 마이그레이션 가이드

## 1. CMake 패키지 버전

`find_package` 호출의 최소 버전을 `0.3`으로 업데이트합니다.

```cmake
# 이전 (v0.1.0)
find_package(Semantoryta 0.1 CONFIG REQUIRED)

# 변경 (v0.3.0)
find_package(Semantoryta 0.3 CONFIG REQUIRED)
```

## 2. C++ Public API 호환성

기존 v0.1.0의 C++ Public API(`Runtime`, `Context`, `ScriptInstance`, `Value`, `BindingRegistry`, `Scheduler`, `HotReloader`, `DebugSession`, `Profiler`, `BytecodeCache`, `IScriptBackend`)는 **소스 호환성을 유지**합니다.

### 추가된 기능 (선택적 사용)

- **메모리 · GC 제어**:
  - `ContextConfig::allocator` (`CustomAllocator`)로 컨텍스트별 커스텀 메모리 할당자를 지정할 수 있습니다.
  - `ContextConfig::gcPolicy` (`GcPolicy`) 또는 `Context::setGcPolicy()` / `Context::gcStep()`으로 GC 정책 및 점진적 GC를 제어할 수 있습니다.
  - `MemoryStats`에 `deallocations`, `gcRuns`, `gcTimeNs`가 추가되었고, `RuntimeStats`에 전체 컨텍스트 메모리/GC 집계 필드가 추가되었습니다.
- **실행 상태 제어 · 재사용 · 취소**:
  - `Context::state()`, `pause()`, `resumeExecution()`, `reset()`, `setCancellationToken()`을 사용할 수 있습니다.
  - `CancellationToken`은 `<semantoryta/resource/ResourceLimits.hpp>`로 이동되었으며, `<semantoryta/scheduler/Scheduler.hpp>`를 통해 기존과 동일하게 접근할 수 있습니다.
- **바이트코드 검증 · 역어셈블**:
  - `Context::load()`에 `SourceKind::Bytecode`를 전달하면 백엔드의 `validateBytecode()`가 자동 실행되어 손상·버전 불일치 바이트코드를 차단합니다.
  - `Context::validateBytecode()`, `Context::disassembleBytecode()`, `Context::dumpBytecode()`를 직접 호출할 수 있습니다.
- **결정론적 실행 · 스냅샷**:
  - `Context::setDeterministicTime()`, `resetDeterministicState()`, `saveSnapshot()`, `restoreSnapshot()`을 사용할 수 있습니다.
- **Native Binding**:
  - `std::span<const T>` (`ValueLike<T>`) 매개변수를 직접 바인딩할 수 있습니다.
  - 동일 모듈의 중복 상수, 동일 클래스의 중복 속성은 이제 `BindingRegistry::validate()`에서 오류로 검출됩니다.

## 3. C ABI 호환성

`SEMANTORYTA_ABI_VERSION`은 `1`을 유지하며, 기존 바이너리 호출자와 **하위 호환**됩니다.
- `semantoryta_runtime_statistics` 구조체는 끝부분에 메모리/GC 집계 필드가 추가되었으며, `struct_size`를 통해 구버전 호출자와 호환됩니다.
- 신규 함수: `semantoryta_version_numbers`, `semantoryta_context_get_memory_stats`, `semantoryta_context_get_execution_stats`, `semantoryta_context_collect_garbage`, `semantoryta_context_pause`, `semantoryta_context_resume`, `semantoryta_context_reset`, `semantoryta_backend_validate_bytecode`.
