/* Semantoryta 백엔드 플러그인 C ABI (Plugin 모듈). docs/PLUGINS.md.
 *
 * 외부 개발자가 새 언어 런타임을 Semantoryta 에 붙이는 안정된 C 경계. C++ 컴파일러 · STL ABI 와 무관하다:
 *   - 구조체는 struct_size 로 버전을 판별한다 (뒤에만 필드를 더한다).
 *   - 값은 SMV1 바이트 (semantoryta/serialization/ValueSerializer.hpp — 형식 문서 docs/VALUE_FORMAT.md) 로 건넌다.
 *   - 가변 길이 출력 (결과 값 · 오류 메시지) 은 호스트가 준 sink 에 쓴다 — 메모리 소유권이 경계를 넘지 않는다.
 *   - 오류 = 0 이 아닌 상태 코드 (semantoryta::ErrorCode 값) + sink 에 UTF-8 메시지.
 *   - C++ 예외 · longjmp 를 경계 밖으로 내보내지 않는다.
 *
 * 플러그인은 신뢰된 네이티브 코드다: 호스트 애플리케이션만 불러온다 (스크립트는 플러그인을 불러올 수 없다). 플러그인이
 * 보고한 capability (명령 한도 등) 는 플러그인의 주장이며, Semantoryta 는 그것을 검증하지 않는다.
 *
 * 내보내기: const semantoryta_plugin_backend_v1* semantoryta_plugin_entry(uint32_t host_abi_version);
 * 스레드: 한 컨텍스트 (ctx) 는 한 번에 한 스레드에서만. interrupt 는 어느 스레드에서나.
 */
#ifndef SEMANTORYTA_PLUGIN_H
#define SEMANTORYTA_PLUGIN_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SEMANTORYTA_PLUGIN_ABI_VERSION_1 1u

#if defined(_WIN32)
#define SEMANTORYTA_PLUGIN_EXPORT __declspec(dllexport)
#else
#define SEMANTORYTA_PLUGIN_EXPORT __attribute__((visibility("default")))
#endif

/* 가변 길이 출력: 플러그인이 write 를 여러 번 불러도 된다 (이어 붙인다). */
typedef struct semantoryta_plugin_sink {
    void* user;
    void (*write)(void* user, const uint8_t* data, size_t size);
} semantoryta_plugin_sink;

/* 컨텍스트 정책 (호스트 → 플러그인). 한도 0 = 없음. */
typedef struct semantoryta_plugin_policy {
    uint32_t struct_size;
    uint32_t trust; /* 0 Trusted, 1 Restricted, 2 Isolated */
    uint64_t context_id;
    uint64_t instruction_limit;
    uint64_t memory_limit;
    uint64_t wall_time_ms;
    uint32_t stack_depth;
    uint32_t deterministic;
    uint64_t seed;
    const char* name; /* UTF-8, 호출 동안 유효 */
} semantoryta_plugin_policy;

/* 호스트 서비스 (호스트 → 플러그인). 컨텍스트가 사는 동안 유효. */
typedef struct semantoryta_plugin_host {
    uint32_t struct_size;
    uint32_t abi_version;
    void* host_data;
    /* 등록된 네이티브 함수 호출 (권한 · 스레드 검사는 호스트가). args = SMV1 Array, 결과 = SMV1 값 · 오류 메시지 */
    int32_t (*call_native)(void* host_data, const char* qualified_name, const uint8_t* args, size_t args_size,
                           semantoryta_plugin_sink* result);
    void (*print)(void* host_data, const char* text, size_t size);
} semantoryta_plugin_host;

typedef struct semantoryta_plugin_backend_v1 {
    uint32_t struct_size;
    uint32_t abi_version; /* SEMANTORYTA_PLUGIN_ABI_VERSION_1 */
    const char* name;       /* 등록 이름 ("echo") */
    const char* language;   /* "Echo 1.0" */
    const char* version;
    const char* extensions; /* ";" 로 구분 (".echo;.ech") */
    const char* license;
    uint64_t capabilities; /* semantoryta::Capability 비트 */

    void* (*context_create)(const semantoryta_plugin_host* host, const semantoryta_plugin_policy* policy,
                            semantoryta_plugin_sink* error);
    void (*context_destroy)(void* ctx);
    int32_t (*load)(void* ctx, const char* name, const uint8_t* code, size_t size, uint64_t* script,
                    semantoryta_plugin_sink* error);
    int32_t (*execute)(void* ctx, uint64_t script, semantoryta_plugin_sink* result);
    int32_t (*unload)(void* ctx, uint64_t script);
    /* 전역 함수 호출. args = SMV1 Array, 결과 = SMV1 값 (status 0) · 오류 메시지 (status != 0) */
    int32_t (*call)(void* ctx, const char* function, const uint8_t* args, size_t args_size,
                    semantoryta_plugin_sink* result);
    /* 함수가 있으면 1 */
    int32_t (*has_function)(void* ctx, const char* function);
    void (*interrupt)(void* ctx);
} semantoryta_plugin_backend_v1;

typedef const semantoryta_plugin_backend_v1* (*semantoryta_plugin_entry_fn)(uint32_t host_abi_version);

#ifdef __cplusplus
}
#endif

#endif /* SEMANTORYTA_PLUGIN_H */
