/* 24. C ABI 예제 — 순수 C 에서 Semantoryta 사용 */
#include <semantoryta/ffi/semantoryta.h>

#include <stdio.h>
#include <string.h>

int main(void) {
    semantoryta_runtime* rt = NULL;
    semantoryta_context* ctx = NULL;
    semantoryta_value* result = NULL;
    uint64_t script = 0;
    double v = 0;
    const char* code = "return 6 * 7.5";

    printf("Semantoryta %s, C ABI %u\n", semantoryta_version_string(), semantoryta_abi_version());
    if (semantoryta_runtime_create_default(&rt) != SEMANTORYTA_OK ||
        semantoryta_context_create_simple(rt, "c", "lua", SEMANTORYTA_TRUST_RESTRICTED, &ctx) != SEMANTORYTA_OK ||
        semantoryta_script_load(ctx, "c.lua", code, strlen(code), &script) != SEMANTORYTA_OK ||
        semantoryta_script_execute(ctx, script, &result) != SEMANTORYTA_OK ||
        semantoryta_value_as_double(result, &v) != SEMANTORYTA_OK) {
        fprintf(stderr, "error: %s\n", semantoryta_last_error());
        return 1;
    }
    printf("result = %g\n", v);
    semantoryta_value_destroy(result);
    semantoryta_context_destroy(ctx);
    semantoryta_runtime_destroy(rt);
    return v == 45.0 ? 0 : 1;
}
