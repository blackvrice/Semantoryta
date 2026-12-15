# Semantoryta 0.1.0 — 최종 결과 보고서

작성 2026-12-14. **확인한 환경은 Windows 11 x64, MSVC 19.44 (Debug · Release) 하나뿐이다.** 아래에서 "검증"은 이 환경에서 자동
시험이 통과했다는 뜻이다. Linux · macOS · ARM64 는 코드와 CI 정의만 있고 실행 결과가 없다.

## 1. 진행률

명세 §46 완료 기준 28 개 기준: **충족 19 · 부분 9 · 미충족 0** — 단, "충족"은 Windows x64 기준이다.
부분: 다중 OS (Windows 만 검증), ARM64 (미검증), Sandbox 호환 (컴파일러 · VM 수준 — 엔진 통합 전), Nova (진단만), Luau (없음),
Async (Promise · Future 연동 없음), 격리 (Windows 만, 네트워크 · 파일 읽기 제한 없음), 디버거 (Lua 만, DAP 없음),
직렬화 (Serivexa 연동 없음).
명세 전체 (§6 ~ §43 의 세부 기능 · 1.0 목표) 로 보면 0.1.0 범위를 끝낸 단계다 — [ROADMAP.md](../ROADMAP.md).

## 2. 모듈별 상태

범례: ● 됨 · ◐ 부분 · ○ 안 됨. 플랫폼 열 = Windows x64 에서 확인. "보안 시험" = 자체 자동 시험이 있음 (외부 보안 검증 · 퍼징은
어느 모듈도 아직 없다 — 그래서 "보안 검증 완료" 인 모듈은 없다). "배포 가능" = 0.1.0 은 미출시이고 SandboxScript 라이선스가
정해지지 않아 모두 ○.

| 모듈 | 설계 | 구현 | 단위 시험 | 통합 시험 | 플랫폼 | 보안 시험 | 비고 |
|---|---|---|---|---|---|---|---|
| Core · Value · Type | ● | ● | ● | ● | Win | ● (잘린 · 잘못된 SMV1) | 수학 형식 · 핸들 포함 |
| Serialization (JSON · SMV1) | ● | ● | ● | ● | Win | ● | Serivexa 연동 ○ |
| Permission | ● | ● | ● | ● | Win | ● | |
| Resource limits | ● | ● | ● | ● | Win | ● | 파일 핸들 한도는 바인딩 몫 |
| Event | ● | ● | ● | ● (Lua 구독) | Win | ● (재진입) | 교차 언어 이벤트 ● |
| Backend 인터페이스 · 능력 | ● | ● | ● | ● | Win | — | |
| Runtime · Context · Instance | ● | ● | ● | ● | Win | ● (오류 격리) | |
| Lifecycle | ● | ● | ● | ● | Win | ● (잘못된 전환) | Sandbox 이름 대응 ● |
| Binding (함수 · 클래스 · 기본 인자 · 권한) | ● | ● | ● | ● | Win | ● | 가변 인자 · 오버로드: 구현 여부 개별 시험 없음 ◐ |
| Reflection 생성기 | ● | ● | ● | ● (Nova 선언 `nova check`) | Win | — | 불일치 검출 ● |
| Module resolver | ● | ● | ● | ● | Win | ● (경로 탈출) | |
| Package (매니페스트 · 의존성 · 잠금 · 무결성) | ● | ● | ● | ○ | Win | ● (훅 거부 · 변조) | 서명 ○ |
| Scheduler · Coroutine | ● | ● | ● | ● | Win | ● (취소) | Async/Promise ○ |
| Hot reload | ● | ● | ● | ● | Win | — | 파일 감시 poll ● (시험은 reload 경로) |
| Debugger | ● | ◐ | ● | ○ | Win | ● (Restricted 거부) | Lua 만, DAP ○ |
| Profiler | ● | ● | ● | ○ | Win | — | Chrome trace · folded stacks |
| Bytecode cache | ● | ● | ● | ○ | Win | ● (손상 파일) | |
| Plugin (C ABI v1) | ● | ● | ● (정적) | ○ | Win | ● (능력 주장 무시) | 동적 로딩은 실패 경로만 시험 |
| Isolation (Worker) | ● | ◐ | ● | ● (CLI `--isolated`) | Win | ● (시간 초과 · 메모리 · 호스트 호출) | POSIX 미검증, 네트워크 ○ |
| FFI (C ABI) | ● | ● | ● (C11) | ● (consumer) | Win | ● (UTF-8 · NULL) | 다른 언어 바인딩 패키지 ○ |
| CLI | ● | ● | ○ | ● (수동 확인) | Win | — | |
| Lua 백엔드 | ● | ● | ● | ● | Win | ● | |
| SandboxScript 백엔드 | ● | ● | ● | ● | Win | ● | 언어 · 게임 API 표 분리 (`ApiProfile`), 인터럽트 · 벽시계 · 디버거 시험함 |
| Nova 백엔드 | ● | ◐ | ● (진단) | ○ | Win | ● (Restricted 거부) | 실행은 clang 없어 미확인 |
| Luau · JS · TS · Wasm · Python | ◐ (검토) | ○ | ○ | ○ | — | — | 디렉터리를 만들지 않았다 |
| ECS · Game API · integrations | ◐ (설계) | ○ | ○ | ○ | — | — | 실행 영역 (Server/Client) 검사는 ● |
| 패키징 · consumer | ● | ● | — | ● | Win | — | zip + SHA-256 + SBOM |
| CI | ● | ● (정의) | — | — | 실행 안 함 | — | |

## 3. 언어별 기능 · Capability

[BACKENDS.md](BACKENDS.md) §1 의 능력표 (CLI 출력 그대로). 요약: Lua 가 가장 넓다 (코루틴 · 디버깅 · 인터럽트 · 프로파일),
SandboxScript 는 Sandbox 호환 · 결정론, Nova 는 진단 · 신뢰된 네이티브 실행만.

## 4. 운영체제 · CPU

| | x64 | ARM64 |
|---|---|---|
| Windows (MSVC) | **빌드 · 시험 · 패키지 · consumer 검증** | 미검증 (CI 없음 — GitHub 호스티드 러너 필요) |
| Linux (GCC 14 · Clang 19) | CI 정의만 | CI 정의만 (`ubuntu-24.04-arm`, Axiontela SOURCE 모드) |
| macOS (AppleClang) | 미검증 (Axiontela 패키지가 arm64 만) | CI 정의만 |

## 5. SDK 의존 구조

필수: Axiontela 0.1.0 (고정 버전 패키지, SHA-256). 선택: Lua 5.4.7 (빌드 때 받음), Nova 컴파일러 (실행 시). 상위 SDK
(Serivexa · Cytoryta · Nexoryta · Thesoryta · Dynamoryta · Sonoryta · Afferoryta · Kinetoryta · Graphics SDK · Genesyra) 에는
의존하지 않는다 — 연동은 상위 프로젝트의 바인딩. 순환 없음 ([ARCHITECTURE.md](ARCHITECTURE.md) §3). 다른 저장소는 고치지 않았다
(Nova 요구 사항은 [NOVA_INTEGRATION.md](NOVA_INTEGRATION.md) §3).

## 6. 공개 API

C++: [API.md](API.md). C ABI v1 · 플러그인 ABI v1: [C_ABI.md](C_ABI.md). 네이티브 바인딩: 한 번 등록 → 모든 백엔드가
`IHostBridge::callNative` 로 호출 (권한 · 스레드 · 인자 · 객체 수명 검사가 여기서만).

## 7. Nova · Sandbox

- Nova: CLI 연동 — `nova check` 진단 (시험 완료), `nova run` (Trusted, clang 필요 — 미확인), 함수 호출 등은 Nova 임베딩 API 대기.
- Sandbox: 컴파일러 · 검증기 · VM 을 수정 없이 이전, `defineSystem` 인스턴스 · 콜백 이름 · 호스트 함수 → 바인딩 · 실행 영역 ·
  능력 마스크 시험 완료. Sandbox 엔진 쪽 통합 (`core/script` 교체) 은 하지 않았다 — 조건은 [SANDBOX_MIGRATION.md](SANDBOX_MIGRATION.md) §6.
  Sandbox 에서 지울 수 있게 될 중복: `script/lang`, `script/vm`, `script/api` 의 언어 부분, `script/sdk` (Semantoryta 생성기와 합칠 때).

## 8. 보안

정책 · 격리 · 시험 결과 · 한계: [SECURITY.md](SECURITY.md). 이 작업 중 실제로 찾아 고친 결함: 코루틴 안에서 명령 한도가
걸린 뒤 바깥 코드가 `coroutine.resume` 의 실패를 무시하고 정상 종료하던 경로 → 이제 호출 전체가 InstructionLimitExceeded.

## 9. 시험 결과 (Windows x64, Debug · Release 모두)

- `semantoryta_tests`: 52 개 시험 (core 7 · Lua 런타임 21 · SandboxScript 9 · 격리 7 · 생성기 · 패키지 · 캐시 · 플러그인 6 · Nova 2) — 전부 통과
  (Nova 시험은 `SEMANTORYTA_NOVA` 가 있을 때만; 없으면 건너뛰고 통과로 세지 않는다)
- `semantoryta_c_abi`: 통과. 예제 8 개 (ctest 로 실행): 통과.
- 설치 패키지 → 독립 consumer (C++ · C, Debug · Release): 통과.
- 미실행: ASan · UBSan · TSan, 퍼징, 다른 OS.

## 10. 성능 · 크기

벤치마크: [BENCHMARKS.md](BENCHMARKS.md) (Release, i7-14700K). 대표값: 네이티브→Lua 호출 303 ns, Lua→네이티브 238 ns,
교차 언어 호출 594 ns, 1 만 인스턴스 프레임 3.6 ms, 인스턴스당 약 0.9 KB, 핫 리로드 (100 인스턴스) 0.61 ms, Worker 호출 왕복 56 µs.

| 크기 (Windows x64 Release) | |
|---|---|
| `semantoryta_c.dll` (C ABI + Lua + SandboxScript + Nova 전부, 정적 링크) | 1.84 MB |
| `semantoryta.exe` (CLI) | 1.94 MB |
| `semantoryta-worker.exe` | 1.75 MB |
| 패키지 zip (Debug + Release, 헤더, CMake) | 48.1 MB (심볼 zip 12.9 MB 별도) |
| 정적 라이브러리 (.lib, Release): Core 17.4 MB · Runtime 39.5 MB · BackendLua 6.7 MB + lua54 1.3 MB · BackendSandboxScript 7.3 MB + vm 22.3 MB · BackendNova 4.8 MB · Isolation 9.0 MB | 오브젝트 아카이브 크기 — 링크 결과 크기가 아니다 |

백엔드별 링크 크기 (백엔드 하나만 켠 빌드) 는 측정하지 않았다.

소스 (빈 줄 · 주석 포함 줄 수): 라이브러리 14,096 · 백엔드 어댑터 3,958 · 도구 670 · 시험 1,390 · 예제 · 벤치 631.
이전한 Sandbox 코드 20,357 (vendor, 수정 없음). Lua 는 저장소에 없다 (빌드 때 받음).

## 11. 알려진 한계

1. Windows x64 외 미검증 (POSIX 격리 코드는 한 번도 컴파일되지 않았다).
2. Worker 격리에 네트워크 · 파일 읽기 제한이 없다 (모든 OS).
3. SandboxScript: 함수 · 예외 중단점과 임의 식 evaluate 는 없다 (VM 디버그가 경로 식만 지원). API 프로필은 프로세스에 하나.
4. Nova: 임베딩 API 가 없어 함수 호출 · 한도 · 인스턴스 불가; 실행은 LLVM/clang 필요.
5. Luau · JavaScript · TypeScript · Wasm · Python 백엔드 없음; ECS · 게임 API · integrations 없음; DAP 없음.
6. 패키지 서명 · 퍼징 · 새니타이저 · 외부 보안 검토 없음.
7. C++ 라이브러리는 정적만 (공유 라이브러리는 안정 C ABI `semantoryta_c`) — C++ ABI 를 DLL 경계로 내보내지 않는 의도된 선택.
8. Sandbox 저장소에 라이선스가 없어 SandboxScript 를 포함한 배포 전 결정이 필요.
9. CI 는 정의만 했고 GitHub 에서 실행하지 않았다 (Axiontela `v0.1.0` 태그 존재 여부도 확인 못 함).

## 12. 다음 계획

[ROADMAP.md](../ROADMAP.md): 0.2.0 (다중 OS CI · 새니타이저 · 퍼징) → Sandbox 통합 브랜치 → Luau → 격리 강화 → Wasm/JS.
