// 다음 lua_newstate 의 문자열 해시 씨앗 (스레드마다). semantoryta_lua_config.h 참고.
namespace {
thread_local unsigned int t_seed = 0;
} // namespace

unsigned int semantoryta_lua_seed(void) {
    return t_seed;
}

void semantoryta_lua_set_seed(unsigned int seed) {
    t_seed = seed;
}
