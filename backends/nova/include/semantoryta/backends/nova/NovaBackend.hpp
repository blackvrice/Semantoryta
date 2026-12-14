#pragma once
// Nova 백엔드 (Semantoryta::BackendNova) — Nova 컴파일러 CLI 연동. docs/NOVA_INTEGRATION.md.
//
// Nova (blackvrice/nova) 는 지금 Rust 로 된 컴파일러 CLI 다: 문법 · 타입 검사 (nova check) 와 LLVM 을 거친 네이티브
// 빌드 · 실행 (nova build · nova run — clang 필요). 인터프리터 · 바이트코드 · 임베딩 API 는 없다. 그래서 이 백엔드는:
//   - load    = nova check (--diagnostic-format json) → 구조화된 진단 (N 코드 · 파일 · 줄 · 열). 원문은 컨텍스트 전용 임시
//               폴더에 쓴다.
//   - execute = nova run (자식 프로세스) — 표준 출력은 스크립트 print 로, 종료 코드는 결과 값 (Int32). 네이티브 코드라
//               Trusted 컨텍스트에서만. 시간 초과 (wallTimeMs) · interrupt 이면 자식 프로세스를 죽인다.
//   - 함수 호출 · 전역 · 값 교환 · 네이티브 바인딩 · 인스턴스 · 디버거 = 지원하지 않는다 (Unsupported) — Nova 임베딩 API
//     요구사항 (docs/NOVA_INTEGRATION.md "요구사항 N-1 …") 이 채워지면 이 백엔드 뒤에서 바꾼다.
// 신뢰되지 않은 Nova 코드는 실행하지 않는다: 명령 · 메모리 한도를 강제할 수 없으므로 Runtime 이 Restricted 컨텍스트를
// 거부한다.

#include <filesystem>
#include <memory>

#include <semantoryta/backend/Backend.hpp>

namespace semantoryta::backends::nova {

struct NovaBackendConfig {
    // 비면: 환경 변수 SEMANTORYTA_NOVA, 그다음 PATH 의 nova[.exe]
    std::filesystem::path executable;
    u64 checkTimeoutMs = 60000;
    u64 runTimeoutMs = 60000; // 컨텍스트의 wallTimeMs 가 있으면 그것
};

[[nodiscard]] std::unique_ptr<IScriptBackend> createBackend(NovaBackendConfig config = {});
// 설정 · 환경에서 찾은 nova 실행 파일 (없으면 빈 경로)
[[nodiscard]] std::filesystem::path findNovaExecutable(const NovaBackendConfig& config = {});

} // namespace semantoryta::backends::nova
