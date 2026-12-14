#pragma once
// Lua 5.4 백엔드 (Semantoryta::BackendLua). docs/BACKENDS.md "Lua".
//
//   auto rt = semantoryta::Runtime{};
//   rt.registerBackend(semantoryta::backends::lua::createBackend());
//   auto ctx = rt.createContext(semantoryta::ContextConfig::restricted("player-1", "lua"));
//
// 실행 제한 (Restricted 컨텍스트):
//   - 명령 수 · 벽시계 시간 · 인터럽트: 카운트 훅 (기본 1000 명령마다). 한도에 걸리면 그 호출이 끝날 때까지 훅이 매 명령
//     오류를 다시 던진다 — pcall · coroutine.resume 으로 삼켜 계속 돌 수 없다.
//   - 메모리: 컨텍스트 전용 할당자 (한도를 넘는 할당 거절 → Lua 메모리 오류 → MemoryLimitExceeded).
//   - 호출 깊이: 호출 훅 (lua_getstack 으로 한도 깊이 프레임이 있는지 본다).
//   - 표준 라이브러리: base (dofile · loadfile 없음, load 는 텍스트 청크만), string (dump 없음), table, math, utf8,
//     coroutine. io · os · package · debug 없음. system.time 권한이 있고 결정적 모드가 아니면 os.time · os.clock · os.date.
//   - require: 호스트 모듈 해석기 경유 (허락된 뿌리 안의 스크립트 · 허락 목록의 네이티브 모듈만).
//   - 바이너리 청크 (바이트코드) 는 Trusted + allowBytecode 일 때만 (Lua 바이트코드는 검증되지 않는다).
//
// ⚠ 알려진 한계 (docs/SECURITY.md): C 로 구현된 라이브러리 함수 하나가 오래 도는 동안 (예: 병적인 string.find 패턴) 은
// 훅이 불리지 않아 시간 한도 · 인터럽트가 그 함수가 끝난 뒤에야 걸린다. 신뢰되지 않은 외부 코드는 Isolated (Worker 프로세스
// + CPU 시간 한도 + 강제 종료) 로 돌린다.

#include <memory>

#include <semantoryta/backend/Backend.hpp>

namespace semantoryta::backends::lua {

[[nodiscard]] std::unique_ptr<IScriptBackend> createBackend();

} // namespace semantoryta::backends::lua
