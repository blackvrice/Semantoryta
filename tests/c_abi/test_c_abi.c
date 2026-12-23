/* C ABI 시험 — 순수 C11 로 컴파일한다 (C++ 헤더 누출 · 예외가 없는지 확인). 실패하면 0 이 아닌 종료 코드. */
#include <semantoryta/ffi/semantoryta.h>

#include <stdio.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            fprintf(stderr, "%s:%d: CHECK failed: %s (last error: %s)\n", __FILE__, __LINE__, #cond,                   \
                    semantoryta_last_error());                                                                         \
            ++failures;                                                                                                \
        }                                                                                                              \
    } while (0)

static semantoryta_status twice(void* user, semantoryta_value* const* args, size_t count, semantoryta_value** result) {
    int64_t v = 0;
    (void)user;
    if (count != 1 || semantoryta_value_as_int(args[0], &v) != SEMANTORYTA_OK) {
        semantoryta_set_error(SEMANTORYTA_ERROR_INVALID_ARGUMENT, "twice expects one integer");
        return SEMANTORYTA_ERROR_INVALID_ARGUMENT;
    }
    *result = semantoryta_value_create_int(v * 2);
    return SEMANTORYTA_OK;
}

int main(void) {
    semantoryta_runtime* rt = NULL;
    semantoryta_context* ctx = NULL;
    semantoryta_value* result = NULL;
    uint64_t script = 0;
    int64_t n = 0;
    const char* text = NULL;
    size_t len = 0;
    char* json = NULL;

    CHECK(semantoryta_abi_version() == SEMANTORYTA_ABI_VERSION);
    CHECK(strlen(semantoryta_version_string()) > 0);
    CHECK(semantoryta_runtime_create_default(&rt) == SEMANTORYTA_OK);
    CHECK(semantoryta_backend_count(rt) >= 1);
    CHECK(semantoryta_function_register(rt, "host", "twice", twice, NULL, "host.use") == SEMANTORYTA_OK);

    {
        semantoryta_context_config cfg;
        const char* perms[] = {"host.use"};
        const char* mods[] = {"host"};
        memset(&cfg, 0, sizeof(cfg));
        cfg.struct_size = sizeof(cfg);
        cfg.name = "c";
        cfg.backend = "lua";
        cfg.trust = SEMANTORYTA_TRUST_RESTRICTED;
        cfg.permissions = perms;
        cfg.permission_count = 1;
        cfg.native_modules = mods;
        cfg.native_module_count = 1;
        cfg.wall_time_ms = 60000; /* 아래에서 명령 수 한도를 본다 — ASan 빌드에서 시간 한도가 먼저 걸리지 않게 */
        CHECK(semantoryta_context_create(rt, &cfg, &ctx) == SEMANTORYTA_OK);
    }
    /* 컨텍스트가 생긴 뒤 등록은 거부 */
    CHECK(semantoryta_function_register(rt, "host", "late", twice, NULL, NULL) == SEMANTORYTA_ERROR_INVALID_STATE);

    {
        const char* code = "function greet(name) return 'hi ' .. name end\nreturn require('host').twice(21)";
        CHECK(semantoryta_script_load(ctx, "c.lua", code, strlen(code), &script) == SEMANTORYTA_OK);
        CHECK(semantoryta_script_execute(ctx, script, &result) == SEMANTORYTA_OK);
        CHECK(semantoryta_value_as_int(result, &n) == SEMANTORYTA_OK && n == 42);
        semantoryta_value_destroy(result);
        result = NULL;
    }
    {
        semantoryta_value* arg = semantoryta_value_create_string("C", 1);
        CHECK(semantoryta_function_invoke(ctx, "greet", &arg, 1, &result) == SEMANTORYTA_OK);
        CHECK(semantoryta_value_as_string(result, &text, &len) == SEMANTORYTA_OK && len == 4 && memcmp(text, "hi C", 4) == 0);
        semantoryta_value_destroy(arg);
        semantoryta_value_destroy(result);
        result = NULL;
    }
    /* 오류 경로: 문법 오류 · 무한 루프 · 잘못된 UTF-8 · NULL */
    {
        uint64_t bad = 0;
        CHECK(semantoryta_script_load(ctx, "bad.lua", "local = 1", 9, &bad) == SEMANTORYTA_ERROR_SYNTAX);
        CHECK(strlen(semantoryta_last_error()) > 0);
        CHECK(semantoryta_script_load(ctx, "loop.lua", "while true do end", 17, &bad) == SEMANTORYTA_OK);
        CHECK(semantoryta_script_execute(ctx, bad, NULL) == SEMANTORYTA_ERROR_INSTRUCTION_LIMIT);
        CHECK(semantoryta_value_create_string("\xff\xfe", 2) == NULL);
        CHECK(semantoryta_script_load(NULL, "x", "", 0, &bad) == SEMANTORYTA_ERROR_INVALID_HANDLE);
        CHECK(semantoryta_value_as_int(NULL, &n) == SEMANTORYTA_ERROR_INVALID_ARGUMENT);
    }
    /* 값 · JSON */
    {
        semantoryta_value* map = semantoryta_value_create_map();
        semantoryta_value* arr = semantoryta_value_create_array();
        semantoryta_value* one = semantoryta_value_create_int(1);
        semantoryta_value* got = NULL;
        semantoryta_value* parsed = NULL;
        CHECK(semantoryta_value_array_push(arr, one) == SEMANTORYTA_OK);
        CHECK(semantoryta_value_map_set(map, "list", arr) == SEMANTORYTA_OK);
        CHECK(semantoryta_value_to_json(map, &json) == SEMANTORYTA_OK && strcmp(json, "{\"list\":[1]}") == 0);
        CHECK(semantoryta_value_from_json(json, strlen(json), &parsed) == SEMANTORYTA_OK);
        CHECK(semantoryta_value_map_get(parsed, "list", &got) == SEMANTORYTA_OK && semantoryta_value_size(got) == 1);
        CHECK(semantoryta_value_type(got) == SEMANTORYTA_VALUE_ARRAY);
        semantoryta_string_free(json);
        semantoryta_value_destroy(got);
        semantoryta_value_destroy(parsed);
        semantoryta_value_destroy(one);
        semantoryta_value_destroy(arr);
        semantoryta_value_destroy(map);
    }
    {
        semantoryta_runtime_statistics st;
        semantoryta_memory_stats ms;
        semantoryta_execution_stats es;
        uint32_t maj = 0, min = 0, pat = 0;
        const uint8_t bad_bc[] = {0x00, 0x01, 0x02, 0x03};

        semantoryta_version_numbers(&maj, &min, &pat);
        CHECK(maj == 0 && min >= 1);

        memset(&st, 0, sizeof(st));
        st.struct_size = sizeof(st);
        CHECK(semantoryta_runtime_get_statistics(rt, &st) == SEMANTORYTA_OK && st.contexts == 1 &&
              st.native_calls >= 1 && st.total_heap_bytes > 0);

        memset(&ms, 0, sizeof(ms));
        ms.struct_size = sizeof(ms);
        CHECK(semantoryta_context_collect_garbage(ctx) == SEMANTORYTA_OK);
        CHECK(semantoryta_context_get_memory_stats(ctx, &ms) == SEMANTORYTA_OK && ms.heap_bytes > 0 &&
              ms.allocations > 0 && ms.gc_runs >= 1);

        memset(&es, 0, sizeof(es));
        es.struct_size = sizeof(es);
        CHECK(semantoryta_context_get_execution_stats(ctx, &es) == SEMANTORYTA_OK && es.calls >= 2);

        /* 일시정지 -> 호출 거부 -> 재개 -> 리셋 */
        CHECK(semantoryta_context_pause(ctx) == SEMANTORYTA_OK);
        CHECK(semantoryta_function_invoke(ctx, "greet", NULL, 0, NULL) == SEMANTORYTA_ERROR_INVALID_STATE);
        CHECK(semantoryta_context_resume(ctx) == SEMANTORYTA_OK);
        CHECK(semantoryta_context_reset(ctx) == SEMANTORYTA_OK);

        /* 잘못된 바이트코드 검증 거부 */
        CHECK(semantoryta_backend_validate_bytecode(rt, "lua", bad_bc, sizeof(bad_bc)) ==
              SEMANTORYTA_ERROR_INTEGRITY);
    }
    semantoryta_context_destroy(ctx);
    semantoryta_runtime_destroy(rt);
    semantoryta_runtime_destroy(NULL);
    if (failures == 0) {
        printf("C ABI: all checks passed\n");
    }
    return failures == 0 ? 0 : 1;
}
