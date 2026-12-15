# 백엔드 — 능력 · 언어 · 엔진 검토

## 1. 능력표 (`semantoryta capabilities <backend>` 출력 그대로)

| 능력 | lua | sandboxscript | nova |
|---|---|---|---|
| interpreter | 예 | 예 | 아니오 |
| bytecode | 예 (Trusted 만 불러옴) | 예 (검증기 통과, Trusted 만) | 아니오 |
| jit | 아니오 | 아니오 | 아니오 |
| aot | 아니오 | 아니오 | 예 (`nova run` = LLVM 네이티브, Trusted 만) |
| garbage-collection | 예 | 아니오 (호출마다 아레나) | 아니오 |
| coroutine | 예 | 아니오 | 아니오 |
| async | 아니오 | 아니오 | 아니오 |
| debugging | 예 (중단점 · 단계 · 지역 · evaluate 시험함; 조건 · 함수 · 예외 중단점은 구현만) | 예 (줄 · 조건 중단점 · 단계 · 지역 · 감시 식 · Stop 시험함; 함수 · 예외 중단점 없음, evaluate 는 경로 식만) | 아니오 |
| instruction-limit | 예 | 예 (연료) | 아니오 |
| memory-limit | 예 | 예 | 아니오 |
| execution-interrupt | 예 | 예 (1024 명령 안에; 벽시계 한도 `wallTimeMs` 도) | 예 (자식 프로세스 종료) |
| stack-depth-limit | 예 | 예 | 아니오 |
| state-serialization | 아니오 (인스턴스 `onSave`/`onRestore` 로 값 상태만) | 아니오 | 아니오 |
| deterministic | 예 (고정 씨앗, 시간 함수 제거) | 예 | 아니오 |
| native-binding | 예 | 예 (Sandbox 호스트 함수 표를 통해) | 아니오 |
| module-import | 예 | 예 (상대 import) | 아니오 |
| hot-reload | 예 | 예 | 아니오 |
| profiling | 예 | 아니오 | 아니오 |
| source-compile | 예 | 예 | 예 (`nova check`) |
| parallel-contexts | 예 | 아니오 (시험 안 함) | 아니오 |
| instances | 예 (테이블 = 클래스) | 예 (`defineSystem`) | 아니오 |
| process-isolation | 아니오 (Worker 로 감싸서) | 아니오 | 아니오 |

Restricted 컨텍스트에는 instruction · memory · stack-depth 한도가 있는 백엔드만 쓸 수 있다 → 현재 lua, sandboxscript.
결정 모드는 `deterministic` 백엔드만 → lua, sandboxscript.

## 2. 언어별 검토 (명세 §7)

| 언어 | 후보 엔진 | 라이선스 | 실행 제한 | 판단 · 상태 |
|---|---|---|---|---|
| Sandbox 제한형 TS | Sandbox `script/` | **미지정** (Sandbox 에 LICENSE 없음) | 연료 · 힙 · 깊이, 검증기 | **구현** — 원본 이전 (`backends/sandbox_ts/vendor`) |
| Nova | Nova 컴파일러 | Nova 저장소 | 없음 (임베딩 API 없음) | **부분** — CLI 연동, [NOVA_INTEGRATION.md](NOVA_INTEGRATION.md) |
| Lua | PUC-Rio Lua 5.4 | MIT | hook (명령 · 시간 · 깊이), 할당자 | **구현** |
| Luau | Roblox Luau | MIT | interrupt 콜백, 샌드박스 모드, 타입 검사 | 미구현 — 다음 후보 (C++17 소스, Lua 백엔드 구조 재사용 가능) |
| JavaScript | QuickJS(-ng) | MIT | interrupt handler, 메모리 한도 | 미구현 — 경량 후보 |
| JavaScript | V8 | BSD-3 | isolate 힙 한도, TerminateExecution | 미구현 — 크기 · 빌드 비용이 큼 |
| 일반 TypeScript | tsc/swc → JS 엔진 | — | JS 엔진 따름 | 미구현 — 변환 단계를 컴파일 훅으로 (Sandbox 제한형 TS 와 다름) |
| WebAssembly | Wasmtime | Apache-2.0 | fuel · epoch, 메모리 한도, 검증 | 미구현 — 신뢰되지 않은 네이티브급 코드의 권장 경로 |
| WebAssembly | WAMR · wasm3 | Apache-2.0 · MIT | 인터프리터, 작음 | 미구현 |
| Python | CPython 임베딩 | PSF | **언어 수준 격리 불가** | 미구현 — 하더라도 Isolated (Worker) 전용 |

## 3. 기존 기술 비교 (공개 문서 기준 — 직접 측정한 것은 아님)

| | 임베딩 | 실행 제한 · 격리 | 네이티브 바인딩 | 핫 리로드 | 디버깅 | JIT/AOT | 라이선스 |
|---|---|---|---|---|---|---|---|
| Lua 5.4 | C API, 아주 쉬움 | hook · 할당자 (같은 프로세스) | 스택 API | 직접 구현 | debug 라이브러리 | 없음 (LuaJIT 별개) | MIT |
| Luau | C API (Lua 계열) | interrupt, 샌드박스, 읽기 전용 전역 | Lua 와 같음 | 직접 | 디버거 API | 네이티브 코드 생성 (선택) | MIT |
| QuickJS | C API, 작음 | interrupt, 메모리 한도 | JSValue API | 모듈 다시 불러오기 | 제한적 | 바이트코드 | MIT |
| V8 | C++ API, 큼 | isolate · 힙 한도 · terminate | 템플릿 | 제한적 | Inspector | JIT | BSD-3 |
| JavaScriptCore | C API | 제한적 | JSObjectRef | — | Web Inspector | JIT | LGPL/BSD |
| AngelScript | C++ 등록 API | line callback | 강력한 C++ 등록 | 모듈 재컴파일 | 컨텍스트 디버그 | JIT (외부) | zlib |
| Wren | C API, 작음 | 제한 없음 (fiber) | foreign 메서드 | — | — | 없음 | MIT |
| ChaiScript | 헤더 전용 C++ | 없음 | 템플릿 자동 | — | — | 없음 | BSD |
| Wasmtime | C/C++/Rust API | fuel · epoch · 메모리, 검증된 격리 | host function | 모듈 교체 | DWARF | Cranelift JIT/AOT | Apache-2.0 |
| Wasmer | C API | metering | import | — | — | JIT/AOT | MIT |
| CPython | C API | 격리 불가 (서브인터프리터는 보안 경계 아님) | C 확장 | importlib.reload | pdb | 없음 | PSF |
| Unity | C# (Mono/IL2CPP) | 없음 (신뢰 코드) | P/Invoke | 도메인 리로드 | IDE | IL2CPP AOT | 상용 |
| Unreal | Blueprint · C++ | 없음 | 리플렉션 매크로 | Live Coding | Blueprint 디버거 | C++ 네이티브 | 상용 |
| Godot | GDScript · C# · GDExtension | 없음 | ClassDB | 스크립트 리로드 | 내장 | 없음 (GDScript) | MIT |
| Roblox Luau | Luau | 엄격 샌드박스 + 서버 권위 | 엔진 API | Studio | Studio | 네이티브 (선택) | (엔진 상용) |

Semantoryta 의 위치: Unity · Unreal · Godot 처럼 한 언어에 묶인 엔진 스크립팅이 아니라, Roblox 식 "신뢰되지 않은 스크립트 +
서버 권위" 정책을 여러 엔진 위에 공통으로 거는 계층. 실행 성능은 각 엔진의 몫 (Lua 수치는 [BENCHMARKS.md](BENCHMARKS.md)).
다른 프로젝트의 소스는 복사하지 않았다 — Lua 는 원본 배포물을 받아 빌드하고, Sandbox 코드는 같은 저작자의 원본을 출처와 함께
그대로 둔다.
