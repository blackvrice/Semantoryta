# Semantoryta 로드맵

버전 번호보다 실제 의존성 · 검증이 먼저다. 보안 설계 · C ABI · 시험 · 패키징은 0.1.0 부터 들어 있다.
신뢰되지 않은 스크립트의 공개 실행은 [docs/SECURITY.md §6](docs/SECURITY.md) 이 끝나기 전까지 권장하지 않는다.

| 버전 | 목표 | 상태 |
|---|---|---|
| 0.1.0 | Core · Runtime · Backend 인터페이스 · Value · Context · Instance · 바인딩 · 리플렉션 생성기 · 모듈 · 패키지 · 생명주기 · 이벤트 · 스케줄러 · 코루틴 · 권한 · 한도 · Worker 격리 (Windows) · 핫 리로드 · 디버거 · 프로파일러 · 바이트코드 캐시 · 플러그인 ABI · C ABI · CLI; Lua · SandboxScript 백엔드, Nova CLI 백엔드 | **Windows x64 에서 구현 · 시험** (이 저장소) |
| 0.2.0 | Linux · macOS · ARM64 CI 통과 (POSIX 격리 코드 첫 검증), ASan/UBSan/TSan 실행, 퍼징 (SMV1 · JSON · 매니페스트 · Worker 프로토콜 · SandboxScript 컴파일러) | CI 정의 완료 (Linux/macOS 미검증) |
| 0.3.0 | 독립 SDK 안정성 · 메모리/GC 정책 · 사용자 정의 할당자 · 바이트코드 검증/역어셈블 · Context 제어(pause/resume/reset/취소) · `std::span` 바인딩 · 결정론적 시각/스냅샷 · Lua 훅/트램펄린 최적화 · C ABI 확장 · 샘플/테스트/패키지 검증 | **완료 (Windows x64 MSVC 검증)** |
| 0.4.0 | Luau 백엔드 (interrupt · 샌드박스 · 타입 선언 생성기와 연결) | |
| 0.5.0 | 격리 강화: Windows AppContainer (네트워크 · 파일 읽기), Linux seccomp + Landlock, macOS sandbox profile; 패키지 서명 | |
| 0.6.0 | WebAssembly (Wasmtime — fuel/epoch), JavaScript (QuickJS-ng), 일반 TypeScript (변환 단계) | |
| 0.7.0 | DAP 어댑터 (`tools/debugger_adapter`), 언어 서비스 (Sandbox `script/tools` 이전 후보) | |
| 0.8.0 | 통합 패키지 (`integrations/*`): Axiontela Time/Log, Serivexa 상태 저장, Cytoryta ECS 컴포넌트 · 시스템, Nexoryta RPC 이벤트 — 각 SDK 의 실제 API 를 확인한 뒤 | |
| 0.9.0 | Nova 임베딩 (Nova N-1 ~ N-4 가 준비되면 앞당긴다) | Nova 쪽 의존 |
| 0.10.0 | 성능: Lua 깊이 한도 hook 비용, 값 변환 경로, 병렬 컨텍스트 실행 (Axiontela Task) | |
| 1.0.0 | C ABI · 플러그인 ABI 고정, C++ API 안정화, 정식 배포 | |

Python 은 Isolated (Worker) 전용으로만 검토한다 — 언어 수준 격리를 가정하지 않는다.
