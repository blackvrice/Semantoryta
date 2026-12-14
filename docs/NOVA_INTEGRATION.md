# Nova 연동

## 1. Nova 의 현재 상태 (확인한 사실)

blackvrice/nova 를 빌드해 확인했다 (`nova.exe` — "Nova 0.1 Stage A / LLVM 21.1.8 adapter", Rust 로 작성).

- 명령: `check`, `build`, `run`, `emit-ir`, `test`, `doc`, `fmt`, `hir`, `mir` 등.
- `nova check <file> --diagnostic-format json` — 진단 한 줄에 JSON 하나 (`code`, `severity`, `message`, `primary.span`
  {path, line, column, end_line, end_column}, `secondary`, `notes`, `suggestions`). 오류면 종료 코드 1.
- `nova run` · `build` 는 LLVM IR 을 만든 뒤 외부 `clang` (환경 변수 `NOVA_CLANG`) 으로 네이티브 실행 파일을 만든다.
  clang 이 없으면 `tool not found: clang` (종료 코드 3). 이 기계에는 clang 이 없어 **실행은 확인하지 못했다.**
- `main` 은 매개변수가 없고 Unit 을 돌려준다 (`func main() { }`).
- **임베딩 API 가 없다** (라이브러리 · C API · 인터프리터 · 바이트코드 형식 없음). FFI 는 `foreign c` 블록으로 C 함수를 부를 수 있다.

## 2. Semantoryta 의 Nova 백엔드 (`backends/nova`)

Nova 를 다시 구현하지 않고 CLI 를 프로세스 밖에서 부른다.

| 동작 | 구현 | 상태 |
|---|---|---|
| load / compile | 컨텍스트별 임시 폴더에 소스를 쓰고 `nova check --diagnostic-format json` → 첫 오류를 `Error` 로 (N1xxx = SyntaxError, 그 밖 = CompileError, 위치 · "+n more"). 임시 경로는 가상 이름으로 바꿔 적는다 | 시험 완료 (`tests/unit/test_nova.cpp`) |
| execute | **Trusted 만** (네이티브 코드). `nova run` 을 시간 한도 (wallTimeMs 또는 60 초) 로, 표준 출력 줄 → 호스트 print, 종료 코드 → Int32 | 구현 · clang 없이 `Unsupported` 경로만 확인 |
| interrupt | 원자 플래그 → 자식 프로세스 종료 | 구현 (단위 시험 없음) |
| 함수 호출 · 전역 · 인스턴스 · 모듈 · 바인딩 | `Unsupported` (N-1) | 미구현 — Nova 쪽 필요 |
| Restricted 컨텍스트 | 거부 (명령 · 메모리 한도를 걸 수 없다) | 시험 완료 |
| 컴파일러 찾기 | `NovaBackendConfig::executable` → `SEMANTORYTA_NOVA` → `PATH` | 구현 |

Nova 에서 Semantoryta 를 부르는 쪽: `semantoryta generate-bindings --format nova` 가 C ABI 의 `foreign c Semantoryta` 선언을
만든다 — `nova check` 로 문법을 확인했다 (종료 코드 0). 실제 링크 · 호출은 clang 이 없어 확인하지 못했다.

## 3. Nova 에 필요한 것 (Nova 개발 요구 사항 — Nova 저장소는 고치지 않았다)

| ID | 요구 | 까닭 |
|---|---|---|
| N-1 | 임베딩 API (C ABI): 컴파일러 · 런타임을 라이브러리로, 모듈 불러오기 · 함수 찾기 · 호출 · 전역 읽기/쓰기 | 함수 호출 · 생명주기 · 이벤트 콜백 |
| N-2 | 값 교환: 정수 · 실수 · 문자열 · 배열 · 맵 · 불투명 핸들을 C 구조로 주고받기 | 공통 Value 변환 |
| N-3 | 호스트 함수 등록 (콜백 + 사용자 포인터) — `foreign` 의 역방향 | 네이티브 바인딩 · 권한 검사 진입점 |
| N-4 | 실행 제한 훅: 명령 (연료) · 메모리 (할당자 주입) · 호출 깊이 · 인터럽트 플래그 | Restricted 컨텍스트 |
| N-5 | 인터프리터 또는 검증 가능한 바이트코드 (또는 Wasm 대상) | 신뢰되지 않은 코드를 네이티브로 돌리지 않기 위해 |
| N-6 | 구조화 진단을 라이브러리 API 로 (지금의 JSON 줄과 같은 내용) | 프로세스 생성 없이 IDE 진단 |
| N-7 | 디버그 정보 · 중단점 훅 (줄 · 함수), 지역 변수 열람 | 통합 디버거 |
| N-8 | 모듈 해석 콜백 (가상 파일 시스템) | 모듈 경로 정책 · 핫 리로드 |
| N-9 | 결정적 모드 (시간 · 난수 · 부동소수 규칙 명시) | 서버 고정 틱 |
| N-10 | 패키지 매니페스트 읽기 API (Nova 패키지 관리자는 Nova 가 소유) | 앱 수준 패키지와 연결 |

N-1 ~ N-4 가 생기면 `NovaBackend` 를 같은 `IScriptBackend` 뒤에서 임베딩 방식으로 바꾼다 — Semantoryta 공개 API 는 그대로다.
JIT · AOT · Self-hosting 으로 가도 능력 (`Jit`, `Aot`) 만 바뀐다.
