/* Semantoryta 의 Lua 빌드 설정 — 모든 Lua 소스 · Lua 백엔드 소스에 강제로 포함된다 (/FI · -include).
 * 문자열 해시 씨앗: Lua 기본값은 시간 · 주소 (ASLR) 로 정해져 실행마다 다르다. 런타임이 lua_newstate 직전에
 * semantoryta_lua_set_seed 로 정한다 — 결정적 컨텍스트는 정책 씨앗에서, 그 밖은 무작위 (해시 충돌 공격 완화). */
#ifndef SEMANTORYTA_LUA_CONFIG_H
#define SEMANTORYTA_LUA_CONFIG_H
unsigned int semantoryta_lua_seed(void);
void semantoryta_lua_set_seed(unsigned int seed);
#define luai_makeseed(L) (semantoryta_lua_seed())
#endif
