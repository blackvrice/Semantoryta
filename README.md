# Semantoryta

독립 크로스 플랫폼 **다중 언어 스크립트 실행 · 관리 SDK** (C++23). 언어 구현이 아니라, 검증된 실행 엔진 · 기존 런타임을
공통 인터페이스 (`IScriptBackend`) 뒤에 두고 컨텍스트 · 권한 · 자원 한도 · 생명주기 · 스케줄링 · 바인딩 · 핫 리로드 ·
디버깅 · 격리를 관리한다.

> 상태: **0.3.0**. Windows x64 (MSVC 19.44, Debug · Release) 에서 빌드 · 시험 · 패키지 · 외부 소비자 검증 완료. Linux · macOS · ARM64 코드는 CI 정의만 있으며 미검증이다.
> 신뢰되지 않은 스크립트의 공개 실행은 보안 검증이 끝나기 전까지 권장하지 않는다 — [docs/SECURITY.md](docs/SECURITY.md).
> 기능별 실제 상태는 [docs/STATUS.md](docs/STATUS.md).

## 백엔드

| 백엔드 | 언어 | 방식 | 상태 |
|---|---|---|---|
| `lua` | Lua 5.4.7 | 임베디드 인터프리터 (C++ 로 컴파일) | 구현 · 시험 완료 |
| `sandboxscript` | Sandbox 의 제한형 TypeScript | Sandbox 에서 옮긴 언어 · VM (`semantoryta::sbs`), 게임 API 표는 호스트가 `ApiProfile` 로 | 구현 · 시험 완료 |
| `nova` | Nova | Nova 컴파일러 CLI (`nova check` · `nova run`) — 프로세스 밖 | 진단만 동작, 실행은 LLVM 도구가 필요 |
| (플러그인) | 아무 언어 | C ABI v1 플러그인 (`semantoryta_plugin.h`) | 구현 · 시험 완료 |

Luau · JavaScript · TypeScript · WebAssembly · Python 백엔드는 **아직 없다** — [ROADMAP.md](ROADMAP.md).

## 빠른 시작

```cpp
#include <semantoryta/backend/BuiltinBackends.hpp>
#include <semantoryta/runtime/Runtime.hpp>
using namespace semantoryta;

Runtime runtime;
registerBuiltinBackends(runtime);
runtime.registerModule("math").function("add", [](double a, double b) { return a + b; });

ContextConfig cfg = ContextConfig::restricted("mod", "lua"); // 기본 거부 + 명령 · 메모리 · 깊이 한도
cfg.modules.nativeAllowlist = {"math"};
Context& ctx = **runtime.createContext(cfg);
auto r = ctx.run(ScriptSource::text("mod.lua", "return require('math').add(1, 2)"));
```

```cmake
find_package(Semantoryta 0.3 CONFIG REQUIRED)
target_link_libraries(app PRIVATE Semantoryta::Semantoryta)   # 또는 Semantoryta::Runtime + Semantoryta::BackendLua
```

C 에서는 `semantoryta_c` 공유 라이브러리와 `<semantoryta/ffi/semantoryta.h>` — [docs/C_ABI.md](docs/C_ABI.md).

## 빌드

```powershell
.\build.cmd --preset windows-msvc
.\build.cmd --build --preset windows-msvc-release
ctest --preset windows-msvc-release
cmake -DPRESET=windows-msvc -P tools/package.cmake      # out/packages/*.zip + .sha256 + SBOM
```

필수 의존성은 [Axiontela](https://github.com/blackvrice/Axiontela) 하나 (`axiontela.lock.json` 의 고정 버전 패키지). Lua 는 고정된
5.4.7 소스를 받아 함께 빌드한다 (SHA-256 확인). 옵션: `SEMANTORYTA_BACKEND_{LUA,SANDBOXSCRIPT,NOVA}`,
`SEMANTORYTA_BUILD_{TESTS,EXAMPLES,BENCHMARKS,TOOLS}`.

## 문서

- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md): 모듈 · 의존 방향 · 실행 단위
- [docs/SECURITY.md](docs/SECURITY.md): 위협 모델 · 신뢰 수준 · OS 별 격리 · 한계
- [docs/BACKENDS.md](docs/BACKENDS.md): 백엔드 능력표 · 언어 · 엔진 검토 · 기술 비교
- [docs/API.md](docs/API.md): C++ API · 바인딩
- [docs/C_ABI.md](docs/C_ABI.md): C ABI · 플러그인 ABI
- [docs/CLI.md](docs/CLI.md): `semantoryta` 명령줄
- [docs/NOVA_INTEGRATION.md](docs/NOVA_INTEGRATION.md): Nova 연동 · Nova 쪽 요구 사항
- [docs/SANDBOX_MIGRATION.md](docs/SANDBOX_MIGRATION.md): Sandbox 스크립트 시스템 분석 · 이전 계획
- [docs/BENCHMARKS.md](docs/BENCHMARKS.md): 변경 전후 실측 결과
- [docs/MIGRATION.md](docs/MIGRATION.md): v0.1.0 → v0.3.0 마이그레이션 가이드
- [docs/STATUS.md](docs/STATUS.md): 최종 보고서 (기능별 상태)
