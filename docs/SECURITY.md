# 보안 — 위협 모델 · 정책 · 격리 · 한계

**요약:** Semantoryta 의 Restricted 실행은 *언어 수준* 제한이고, Isolated 실행은 *프로세스 수준* 제한이다. 둘 다 Windows x64
에서 아래 시험으로만 확인했다. 외부 보안 검토 · 퍼징 · 다른 OS 검증은 아직 없다 — **신뢰되지 않은 스크립트의 공개 실행에
쓰기 전에 남은 일 (§6) 을 끝내야 한다.**

## 1. 자산과 공격자

| 자산 | 위협 |
|---|---|
| 호스트 프로세스 (게임 서버 · 클라이언트 · 에디터) | 충돌, 무한 루프로 멈춤, 메모리 고갈 |
| 호스트 데이터 · 파일 · 네트워크 | 스크립트가 허락 없이 읽기 · 쓰기 · 연결 |
| 다른 컨텍스트 (다른 플레이어 · Room · 플러그인) | 권한 상승, 상태 엿보기, 교차 호출로 우회 |
| 서버 권위 상태 | 클라이언트 스크립트가 서버 전용 API 호출 |

공격자: 사용자 제작 콘텐츠 · 모드 · 플러그인 스크립트 작성자 (스크립트 소스 · 바이트코드 · 패키지 매니페스트를 마음대로 만든다).
신뢰: 애플리케이션 개발자 코드, 네이티브 플러그인, 호스트가 등록한 바인딩.

## 2. 신뢰 수준

| 수준 | 쓰임 | 강제하는 것 |
|---|---|---|
| Trusted | 애플리케이션 코드 | 권한 검사 생략 가능, 바이트코드 · 디버깅 · FFI 허용 가능 |
| Restricted | 검증된 런타임 위의 사용자 스크립트 | 기본 거부 권한, 명령 · 메모리 · 깊이 한도 필수 (백엔드가 강제할 수 있어야 컨텍스트 생성), 제한 표준 라이브러리, 텍스트 소스만 (바이트코드 거부), 네이티브 모듈 허용 목록 (`*` 거부), `system.native_ffi` · `system.process` 거부 |
| Isolated | 신뢰되지 않은 외부 코드 | 별도 Worker 프로세스 (`WorkerProcess`) — 아래 §4. `Runtime::createContext` 로는 만들지 않는다 (`IsolationUnavailable`) |

## 3. Restricted 실행의 구현

- **권한:** `PermissionSet` (점 구분 이름, `*` 와일드카드, deny 우선). 검사 위치: 네이티브 함수 호출 (`FunctionInfo::permission`),
  모듈 import (`NativeModule::permission`), 이벤트 발행 · 구독, 교차 컨텍스트 호출 (`context.call` + 호출자 ∩ 대상 권한 —
  신뢰된 컨텍스트의 함수를 통해서도 권한이 넓어지지 않는다), 디버깅 (`system.debug`).
- **Lua:** `io`, `os` (시간 함수는 `system.time` 권한 + 비결정 모드에서만), `debug`, `package`, `dofile`, `loadfile`,
  `string.dump` 없음; `load` 는 텍스트 청크만; `require` 는 호스트 모듈 해석기로. 명령 한도 = count hook, 한 번 걸리면
  그 호출이 끝날 때까지 다시 던지고 (pcall · 코루틴으로 삼켜도) 바깥 호출을 실패로 바꾼다. 메모리 한도 = 컨텍스트 할당자.
  깊이 한도 = call hook. 벽시계 한도 = hook 에서 시계 확인. 문자열 해시 씨앗은 컨텍스트마다 무작위 (결정 모드는 고정).
- **SandboxScript:** Sandbox 의 검증기 (`bc::verify`) 를 통과한 바이트코드만, 연료 (명령) · 힙 · 문자열 · 배열 · 깊이 한도.
  **벽시계 한도는 강제하지 않는다** (VM 에 인터럽트가 없다 — 명령 한도가 호출을 끝낸다. 생성 시 경고 로그).
  호스트 함수는 Sandbox 의 콜백별 능력 마스크와 실행 영역 (Server/Client) 을 함께 검사.
- **모듈 경로:** 가상 경로만 (`..` 로 루트 탈출, 절대 경로, 드라이브 문자, 역슬래시 우회 거부), 루트 밖 심볼릭 링크 거부.
- **패키지:** 매니페스트의 설치 · 수명 훅 키 (`scripts`, `install`, `postinstall`, …) 는 오류 — 설치 시 아무 코드도 돌지 않는다.
  파일 SHA-256 무결성 · 목록 밖 파일 거부. **서명 검증은 아직 없다.**
- **진단:** 오류의 파일 경로는 가상 경로 (Nova 백엔드의 임시 경로도 바꿔 적는다). 환경 변수 · 호스트 경로를 스크립트 오류에
  넣지 않는다.

한계: 같은 프로세스 안의 언어 수준 제한은 엔진 버그 (예: Lua VM 취약점) 를 막지 못한다. 네이티브 바인딩의 버그는 호스트
권한으로 돈다. Lua 의 C 함수 (예: 큰 `string.rep`) 한 번 안에서는 count hook 이 불리지 않는다 — 메모리 한도가 대신 막는다.

## 4. Isolated 실행 (Worker 프로세스)

호스트 ↔ Worker: 표준 입출력 파이프, 길이 접두 (u32 LE, 최대 16 MiB) SMV1 프레임. Worker 가 할 수 있는 요청은 `hostcall`
(선언된 `hostFunctions` 이름만, 호스트가 다시 검사) 과 `print` 뿐. 프로토콜 위반 · 요청 시간 초과 = 강제 종료.

| | Windows (검증함) | Linux (코드만, 미검증) | macOS (코드만, 미검증) |
|---|---|---|---|
| 별도 프로세스 · 강제 종료 | Job Object, KILL_ON_JOB_CLOSE | fork/exec + socketpair, SIGKILL, PDEATHSIG | fork/exec + socketpair, SIGKILL |
| 메모리 상한 | Job (프로세스 메모리) | RLIMIT_AS | RLIMIT_AS (효과 제한적) |
| CPU 시간 | Job | RLIMIT_CPU | RLIMIT_CPU |
| 자식 프로세스 금지 | Job ActiveProcessLimit=1 | **없음** (RLIMIT_NPROC 는 사용자 단위라 쓰지 않음) | **없음** |
| 특권 제거 | 제한 토큰 (DISABLE_MAX_PRIVILEGE) + Low 무결성 | PR_SET_NO_NEW_PRIVS | 없음 |
| 파일 쓰기 제한 | Low IL (Medium 이상 객체에 쓰기 불가) | **없음** (RLIMIT_FSIZE=0 은 크기만 — 생성 · 삭제는 못 막음) | 같음 |
| 파일 읽기 제한 | **없음** | **없음** (seccomp · Landlock 계획) | **없음** (sandbox profile 계획) |
| 네트워크 제한 | **없음** (AppContainer 계획) | **없음** | **없음** |
| 환경 · 핸들 | 최소 환경 (SystemRoot), 명시적 상속 목록 | 빈 환경, 소켓 외 fd 닫음, RLIMIT_NOFILE · CORE=0 | 같음 |

`requireIsolation(IsolationRequirements)` 로 필요한 격리를 요구하면, 제공하지 못하는 플랫폼에서는 `IsolationUnavailable` 로
실행을 거부한다 (예: 네트워크 제한을 요구하면 현재 모든 플랫폼에서 거부).

## 5. 검증한 것 (Windows x64, Debug · Release — `ctest`)

| 시험 | 결과 |
|---|---|
| 무한 루프 → InstructionLimitExceeded (pcall · 코루틴으로 삼키기 포함) | 통과 |
| 벽시계 시간 초과 (Lua) | 통과 |
| 다른 스레드의 interrupt | 통과 |
| 메모리 한도 (붙잡아 두는 할당) | 통과 |
| 스택 깊이 한도 | 통과 |
| 표준 라이브러리 제한 (io/os/debug/package/dofile/string.dump 없음, 이진 청크 거부) | 통과 |
| 허용 목록 밖 모듈 · 권한 없는 네이티브 함수 → PermissionDenied (호출되지 않음) | 통과 |
| 모듈 경로 탈출 (`../`, 절대 경로, 드라이브) | 통과 |
| Restricted 의 위험 설정 거부 (FFI 권한, 바이트코드, `*` 허용 목록, Isolated) | 통과 |
| 교차 컨텍스트 권한 상승 (신뢰된 함수 경유) | 통과 (거부) |
| 서버 전용 SandboxScript 시스템을 클라이언트 컨텍스트에서 → 거부 | 통과 |
| 잘못된 · 잘린 SMV1, 큰 프레임 → 거부 | 통과 |
| 망가진 바이트코드 캐시 파일 → 거부 | 통과 |
| 패키지 변조 · 목록 밖 파일 · 설치 훅 → 거부 | 통과 |
| Worker: 스크립트 한도, 응답 없는 Worker 강제 종료 (WorkerCrashed), 프로세스 메모리 한도, 선언된 호스트 호출만 | 통과 |

## 6. 남은 일 (공개 실행 전)

1. 퍼징 (SMV1 · JSON · 패키지 매니페스트 · Worker 프로토콜 · SandboxScript 컴파일러) — 아직 없음
2. Linux · macOS 에서 격리 코드 빌드 · 시험 (CI 에 넣었으나 실행 결과 없음), seccomp/Landlock · macOS sandbox
3. Windows AppContainer (네트워크 · 파일 읽기 제한)
4. 패키지 서명 검증
5. ASan · UBSan · TSan 실행 (CI 프리셋은 있으나 아직 돌려 보지 않음)
6. 외부 보안 검토
