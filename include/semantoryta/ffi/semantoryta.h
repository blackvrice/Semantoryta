/* Semantoryta C ABI (FFI 모듈 — 라이브러리 semantoryta_c). docs/C_ABI.md.
 *
 * C · C# · Rust · Python · Lua · Nova 등 FFI 를 지원하는 언어에서 Semantoryta 를 쓰기 위한 안정된 경계.
 *
 * 규칙
 *   - 불투명 핸들: semantoryta_runtime · semantoryta_context · semantoryta_value. 내용을 들여다보지 않는다.
 *   - 상태 코드: semantoryta_status (0 = SEMANTORYTA_OK, 그 밖 = semantoryta::ErrorCode 값). 실패하면 이 스레드의
 *     마지막 오류 (semantoryta_last_error · semantoryta_last_error_code) 가 설정된다. 성공하면 바뀌지 않는다.
 *   - 문자열: NUL 로 끝나는 UTF-8 (길이를 따로 받는 함수는 NUL 이 없어도 된다). 잘못된 UTF-8 은 거부한다.
 *   - 메모리 소유권:
 *       *_create · *_clone · 출력 매개변수 semantoryta_value** 로 받은 값  → 호출자가 semantoryta_value_destroy.
 *       semantoryta_*_to_json 등이 준 char*                                  → semantoryta_string_free.
 *       const char* 반환 (last_error · backend_name 등)                        → 빌린 것. 문서에 적힌 동안만 유효.
 *       입력으로 넘긴 값은 복사된다 (호출 뒤에도 호출자 소유).
 *   - 구조체: 첫 필드 struct_size = sizeof(구조체). 뒤에만 필드를 더하며, 라이브러리는 struct_size 만큼만 읽는다.
 *   - 스레드: 런타임과 그 컨텍스트는 런타임을 만든 스레드에서만 쓴다 (semantoryta_runtime_interrupt 는 어느 스레드에서나).
 *     값 핸들은 서로 다른 핸들이면 여러 스레드에서 동시에 써도 된다. 같은 핸들을 동시에 바꾸면 안 된다.
 *   - C++ 예외는 이 경계를 넘지 않는다 (내부 오류 = SEMANTORYTA_ERROR_INTERNAL).
 *   - 호출 규칙: 플랫폼 기본 C 호출 규칙 (Windows x64 · SysV · AAPCS64).
 *   - 버전: SEMANTORYTA_ABI_VERSION 이 다르면 호환되지 않는다. semantoryta_abi_version() 으로 실행 시 확인.
 */
#ifndef SEMANTORYTA_H
#define SEMANTORYTA_H

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#if defined(SEMANTORYTA_C_BUILD)
#define SEMANTORYTA_API __declspec(dllexport)
#else
#define SEMANTORYTA_API __declspec(dllimport)
#endif
#else
#define SEMANTORYTA_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define SEMANTORYTA_ABI_VERSION 1u

typedef struct semantoryta_runtime semantoryta_runtime;
typedef struct semantoryta_context semantoryta_context;
typedef struct semantoryta_value semantoryta_value;
typedef int32_t semantoryta_status;

/* 상태 코드 (semantoryta::ErrorCode 와 같은 값) */
enum {
    SEMANTORYTA_OK = 0,
    SEMANTORYTA_ERROR_UNKNOWN = 1,
    SEMANTORYTA_ERROR_INVALID_ARGUMENT = 2,
    SEMANTORYTA_ERROR_INVALID_STATE = 3,
    SEMANTORYTA_ERROR_INVALID_HANDLE = 4,
    SEMANTORYTA_ERROR_NOT_FOUND = 5,
    SEMANTORYTA_ERROR_ALREADY_EXISTS = 6,
    SEMANTORYTA_ERROR_UNSUPPORTED = 7,
    SEMANTORYTA_ERROR_SYNTAX = 8,
    SEMANTORYTA_ERROR_SEMANTIC = 9,
    SEMANTORYTA_ERROR_TYPE = 10,
    SEMANTORYTA_ERROR_COMPILE = 11,
    SEMANTORYTA_ERROR_RUNTIME = 12,
    SEMANTORYTA_ERROR_NATIVE_BINDING = 13,
    SEMANTORYTA_ERROR_MODULE_RESOLUTION = 14,
    SEMANTORYTA_ERROR_PERMISSION_DENIED = 15,
    SEMANTORYTA_ERROR_MEMORY_LIMIT = 16,
    SEMANTORYTA_ERROR_INSTRUCTION_LIMIT = 17,
    SEMANTORYTA_ERROR_TIMEOUT = 18,
    SEMANTORYTA_ERROR_STACK_OVERFLOW = 19,
    SEMANTORYTA_ERROR_INTERRUPTED = 20,
    SEMANTORYTA_ERROR_CANCELLED = 21,
    SEMANTORYTA_ERROR_BACKEND = 22,
    SEMANTORYTA_ERROR_IO = 23,
    SEMANTORYTA_ERROR_INTEGRITY = 24,
    SEMANTORYTA_ERROR_VERSION_MISMATCH = 25,
    SEMANTORYTA_ERROR_ISOLATION_UNAVAILABLE = 26,
    SEMANTORYTA_ERROR_WORKER_CRASHED = 27,
    SEMANTORYTA_ERROR_LIMIT_EXCEEDED = 28,
    SEMANTORYTA_ERROR_INTERNAL = 29
};

enum { SEMANTORYTA_TRUST_TRUSTED = 0, SEMANTORYTA_TRUST_RESTRICTED = 1, SEMANTORYTA_TRUST_ISOLATED = 2 };

/* 값 타입 (semantoryta::ValueType 과 같은 값) */
enum {
    SEMANTORYTA_VALUE_NULL = 0,
    SEMANTORYTA_VALUE_BOOL = 1,
    SEMANTORYTA_VALUE_INT8 = 2,
    SEMANTORYTA_VALUE_INT16 = 3,
    SEMANTORYTA_VALUE_INT32 = 4,
    SEMANTORYTA_VALUE_INT64 = 5,
    SEMANTORYTA_VALUE_UINT8 = 6,
    SEMANTORYTA_VALUE_UINT16 = 7,
    SEMANTORYTA_VALUE_UINT32 = 8,
    SEMANTORYTA_VALUE_UINT64 = 9,
    SEMANTORYTA_VALUE_FLOAT32 = 10,
    SEMANTORYTA_VALUE_FLOAT64 = 11,
    SEMANTORYTA_VALUE_STRING = 12,
    SEMANTORYTA_VALUE_BYTES = 13,
    SEMANTORYTA_VALUE_ARRAY = 14,
    SEMANTORYTA_VALUE_MAP = 15,
    SEMANTORYTA_VALUE_OBJECT = 16,
    SEMANTORYTA_VALUE_FUNCTION = 17,
    SEMANTORYTA_VALUE_HANDLE = 18,
    SEMANTORYTA_VALUE_ENUM = 19,
    SEMANTORYTA_VALUE_CUSTOM = 20,
    SEMANTORYTA_VALUE_VECTOR2 = 21,
    SEMANTORYTA_VALUE_VECTOR3 = 22,
    SEMANTORYTA_VALUE_VECTOR4 = 23,
    SEMANTORYTA_VALUE_QUATERNION = 24,
    SEMANTORYTA_VALUE_MATRIX4 = 25,
    SEMANTORYTA_VALUE_TRANSFORM = 26,
    SEMANTORYTA_VALUE_COLOR = 27,
    SEMANTORYTA_VALUE_ENTITY_HANDLE = 28,
    SEMANTORYTA_VALUE_RESOURCE_HANDLE = 29
};

/* --- 라이브러리 --------------------------------------------------------------------------------- */
SEMANTORYTA_API uint32_t semantoryta_abi_version(void);
SEMANTORYTA_API const char* semantoryta_version_string(void); /* 정적 문자열 */
SEMANTORYTA_API void semantoryta_version_numbers(uint32_t* major, uint32_t* minor, uint32_t* patch);
/* 이 스레드의 마지막 오류 메시지 (없으면 ""). 이 스레드에서 다음 semantoryta_ 호출이 실패할 때까지 유효 */
SEMANTORYTA_API const char* semantoryta_last_error(void);
SEMANTORYTA_API semantoryta_status semantoryta_last_error_code(void);
SEMANTORYTA_API void semantoryta_clear_error(void);
/* 네이티브 콜백 안에서 실패 이유를 남길 때 */
SEMANTORYTA_API void semantoryta_set_error(semantoryta_status code, const char* message);
SEMANTORYTA_API void semantoryta_string_free(char* text);

/* --- 런타임 ------------------------------------------------------------------------------------- */
typedef void (*semantoryta_print_fn)(void* user, const char* text, size_t length);

typedef struct semantoryta_runtime_config {
    uint32_t struct_size;
    const char* name;            /* NULL = "semantoryta" */
    int32_t profiling;           /* 0/1 */
    int32_t register_builtin_backends; /* 0/1 — 빌드에 들어 있는 백엔드 (lua 등) 를 등록 */
    semantoryta_print_fn print;  /* 스크립트 print (NULL = Axiontela 로그) */
    void* print_user;
} semantoryta_runtime_config;

typedef struct semantoryta_runtime_statistics {
    uint32_t struct_size;
    uint64_t backends;
    uint64_t contexts;
    uint64_t instances;
    uint64_t live_objects;
    uint64_t native_calls;
    uint64_t native_calls_denied;
    uint64_t cross_context_calls;
    uint64_t events_published;
    uint64_t total_heap_bytes;
    uint64_t peak_heap_bytes;
    uint64_t total_allocations;
    uint64_t total_deallocations;
    uint64_t total_failed_allocations;
    uint64_t total_gc_runs;
    uint64_t total_gc_time_ns;
} semantoryta_runtime_statistics;

typedef struct semantoryta_memory_stats {
    uint32_t struct_size;
    uint64_t heap_bytes;
    uint64_t peak_heap_bytes;
    uint64_t limit_bytes;
    uint64_t allocations;
    uint64_t deallocations;
    uint64_t failed_allocations;
    uint64_t gc_runs;
    uint64_t gc_time_ns;
} semantoryta_memory_stats;

typedef struct semantoryta_execution_stats {
    uint32_t struct_size;
    uint64_t calls;
    uint64_t instructions;
    uint64_t last_instructions;
    uint64_t errors;
    uint64_t interrupts;
    uint64_t limit_violations;
} semantoryta_execution_stats;

SEMANTORYTA_API semantoryta_status semantoryta_runtime_create(const semantoryta_runtime_config* config,
                                                              semantoryta_runtime** out);
/* 기본 설정 + 내장 백엔드 등록 */
SEMANTORYTA_API semantoryta_status semantoryta_runtime_create_default(semantoryta_runtime** out);
SEMANTORYTA_API void semantoryta_runtime_destroy(semantoryta_runtime* runtime); /* NULL 허용. 모든 컨텍스트도 닫힌다 */
SEMANTORYTA_API semantoryta_status semantoryta_runtime_update(semantoryta_runtime* runtime, double dt_seconds);
SEMANTORYTA_API void semantoryta_runtime_interrupt(semantoryta_runtime* runtime); /* 어느 스레드에서나 */
SEMANTORYTA_API semantoryta_status semantoryta_runtime_get_statistics(semantoryta_runtime* runtime,
                                                                      semantoryta_runtime_statistics* out);

/* --- 백엔드 ------------------------------------------------------------------------------------- */
SEMANTORYTA_API size_t semantoryta_backend_count(semantoryta_runtime* runtime);
/* 이름 (런타임이 사는 동안 유효) */
SEMANTORYTA_API const char* semantoryta_backend_name(semantoryta_runtime* runtime, size_t index);
/* Capability 비트 (semantoryta::Capability 순서 — docs/BACKENDS.md) */
SEMANTORYTA_API semantoryta_status semantoryta_backend_get_capabilities(semantoryta_runtime* runtime, const char* backend,
                                                                        uint64_t* out_bits);
/* 네이티브 백엔드 플러그인 (semantoryta_plugin.h) 을 불러와 등록. 신뢰된 코드만 — 스크립트 입력으로 경로를 정하지 말 것 */
SEMANTORYTA_API semantoryta_status semantoryta_backend_register_plugin(semantoryta_runtime* runtime, const char* library_path);
/* 외부 바이트코드 사전 검증 (실행하지 않는다) */
SEMANTORYTA_API semantoryta_status semantoryta_backend_validate_bytecode(semantoryta_runtime* runtime, const char* backend,
                                                                         const uint8_t* data, size_t length);

/* --- 네이티브 함수 등록 (첫 컨텍스트를 만들기 전에) ------------------------------------------------ */
/* 성공 = SEMANTORYTA_OK 와 *result (NULL 이면 Null 반환. 넘긴 값의 소유권은 라이브러리로). 실패 = 상태 코드 (+ semantoryta_set_error) */
typedef semantoryta_status (*semantoryta_native_fn)(void* user, semantoryta_value* const* args, size_t count,
                                                    semantoryta_value** result);
/* permission: 부르는 데 필요한 권한 (NULL = 없음). 콜백은 런타임 소유 스레드에서 불린다 */
SEMANTORYTA_API semantoryta_status semantoryta_function_register(semantoryta_runtime* runtime, const char* module,
                                                                 const char* name, semantoryta_native_fn fn, void* user,
                                                                 const char* permission);

/* --- 컨텍스트 ----------------------------------------------------------------------------------- */
typedef struct semantoryta_context_config {
    uint32_t struct_size;
    const char* name;
    const char* backend;     /* "lua" */
    uint32_t trust;          /* SEMANTORYTA_TRUST_* */
    uint64_t instruction_limit; /* 0 = 신뢰 수준 기본값 */
    uint64_t memory_limit;
    uint64_t wall_time_ms;
    uint32_t stack_depth;
    int32_t deterministic;
    uint64_t seed;
    const char* const* permissions; /* 허락할 권한 */
    size_t permission_count;
    const char* const* native_modules; /* import 를 허락할 네이티브 모듈 */
    size_t native_module_count;
    const char* module_root; /* 스크립트 모듈 폴더 (NULL = 없음) */
} semantoryta_context_config;

SEMANTORYTA_API semantoryta_status semantoryta_context_create(semantoryta_runtime* runtime,
                                                              const semantoryta_context_config* config,
                                                              semantoryta_context** out);
/* trust 별 기본 설정 (Restricted 는 권한 없음 · 기본 한도) */
SEMANTORYTA_API semantoryta_status semantoryta_context_create_simple(semantoryta_runtime* runtime, const char* name,
                                                                     const char* backend, uint32_t trust,
                                                                     semantoryta_context** out);
SEMANTORYTA_API void semantoryta_context_destroy(semantoryta_context* context); /* NULL 허용 */
SEMANTORYTA_API void semantoryta_context_interrupt(semantoryta_context* context);
SEMANTORYTA_API semantoryta_status semantoryta_context_collect_garbage(semantoryta_context* context);
SEMANTORYTA_API semantoryta_status semantoryta_context_pause(semantoryta_context* context);
SEMANTORYTA_API semantoryta_status semantoryta_context_resume(semantoryta_context* context);
SEMANTORYTA_API semantoryta_status semantoryta_context_reset(semantoryta_context* context);
SEMANTORYTA_API semantoryta_status semantoryta_context_get_memory_stats(semantoryta_context* context,
                                                                        semantoryta_memory_stats* out);
SEMANTORYTA_API semantoryta_status semantoryta_context_get_execution_stats(semantoryta_context* context,
                                                                           semantoryta_execution_stats* out);

/* --- 스크립트 ----------------------------------------------------------------------------------- */
SEMANTORYTA_API semantoryta_status semantoryta_script_load(semantoryta_context* context, const char* name, const char* code,
                                                           size_t length, uint64_t* out_script);
SEMANTORYTA_API semantoryta_status semantoryta_script_load_file(semantoryta_context* context, const char* path,
                                                                uint64_t* out_script);
/* 컴파일만 (오류 확인). 아무것도 실행하지 않는다 */
SEMANTORYTA_API semantoryta_status semantoryta_script_compile(semantoryta_context* context, const char* name,
                                                              const char* code, size_t length);
/* result 가 NULL 이 아니면 결과 값 (호출자가 destroy) */
SEMANTORYTA_API semantoryta_status semantoryta_script_execute(semantoryta_context* context, uint64_t script,
                                                              semantoryta_value** result);
SEMANTORYTA_API semantoryta_status semantoryta_script_unload(semantoryta_context* context, uint64_t script);
/* 핫 리로드 (실패하면 이전 스크립트 유지). 성공하면 *out_new_script */
SEMANTORYTA_API semantoryta_status semantoryta_script_reload(semantoryta_context* context, uint64_t script, const char* code,
                                                             size_t length, uint64_t* out_new_script);

/* 전역 함수 호출 ("update", "Player.move") */
SEMANTORYTA_API semantoryta_status semantoryta_function_invoke(semantoryta_context* context, const char* path,
                                                               semantoryta_value* const* args, size_t count,
                                                               semantoryta_value** result);
SEMANTORYTA_API semantoryta_status semantoryta_global_get(semantoryta_context* context, const char* name,
                                                          semantoryta_value** out);
SEMANTORYTA_API semantoryta_status semantoryta_global_set(semantoryta_context* context, const char* name,
                                                          const semantoryta_value* value);

/* --- 값 ----------------------------------------------------------------------------------------- */
SEMANTORYTA_API semantoryta_value* semantoryta_value_create_null(void);
SEMANTORYTA_API semantoryta_value* semantoryta_value_create_bool(int32_t value);
SEMANTORYTA_API semantoryta_value* semantoryta_value_create_int(int64_t value);
SEMANTORYTA_API semantoryta_value* semantoryta_value_create_uint(uint64_t value);
SEMANTORYTA_API semantoryta_value* semantoryta_value_create_double(double value);
/* UTF-8 이 아니면 NULL (+ 마지막 오류) */
SEMANTORYTA_API semantoryta_value* semantoryta_value_create_string(const char* text, size_t length);
SEMANTORYTA_API semantoryta_value* semantoryta_value_create_bytes(const uint8_t* data, size_t length);
SEMANTORYTA_API semantoryta_value* semantoryta_value_create_array(void);
SEMANTORYTA_API semantoryta_value* semantoryta_value_create_map(void);
/* 하위 호환 이름 (설계 문서의 semantoryta_value_create) = create_null */
SEMANTORYTA_API semantoryta_value* semantoryta_value_create(void);
SEMANTORYTA_API semantoryta_value* semantoryta_value_clone(const semantoryta_value* value);
SEMANTORYTA_API void semantoryta_value_destroy(semantoryta_value* value); /* NULL 허용 */

SEMANTORYTA_API uint32_t semantoryta_value_type(const semantoryta_value* value); /* NULL → SEMANTORYTA_VALUE_NULL */
SEMANTORYTA_API semantoryta_status semantoryta_value_as_bool(const semantoryta_value* value, int32_t* out);
/* 범위 · 정밀도 검사 변환 (손실이면 SEMANTORYTA_ERROR_TYPE) */
SEMANTORYTA_API semantoryta_status semantoryta_value_as_int(const semantoryta_value* value, int64_t* out);
SEMANTORYTA_API semantoryta_status semantoryta_value_as_uint(const semantoryta_value* value, uint64_t* out);
SEMANTORYTA_API semantoryta_status semantoryta_value_as_double(const semantoryta_value* value, double* out);
/* 빌린 포인터: value 가 살아 있고 바뀌지 않는 동안 유효. NUL 로 끝난다 (Bytes 는 NUL 보장 없음) */
SEMANTORYTA_API semantoryta_status semantoryta_value_as_string(const semantoryta_value* value, const char** out_data,
                                                               size_t* out_length);
SEMANTORYTA_API semantoryta_status semantoryta_value_as_bytes(const semantoryta_value* value, const uint8_t** out_data,
                                                              size_t* out_length);

SEMANTORYTA_API size_t semantoryta_value_size(const semantoryta_value* value); /* Array · Map 항목 수 */
/* 새 값 (복사) */
SEMANTORYTA_API semantoryta_status semantoryta_value_array_get(const semantoryta_value* array, size_t index,
                                                               semantoryta_value** out);
SEMANTORYTA_API semantoryta_status semantoryta_value_array_push(semantoryta_value* array, const semantoryta_value* item);
SEMANTORYTA_API semantoryta_status semantoryta_value_map_get(const semantoryta_value* map, const char* key,
                                                             semantoryta_value** out);
SEMANTORYTA_API semantoryta_status semantoryta_value_map_set(semantoryta_value* map, const char* key,
                                                             const semantoryta_value* value);

/* JSON (Null · Bool · 숫자 · String · Array · String 키 Map 만). *out 은 semantoryta_string_free */
SEMANTORYTA_API semantoryta_status semantoryta_value_to_json(const semantoryta_value* value, char** out);
SEMANTORYTA_API semantoryta_status semantoryta_value_from_json(const char* json, size_t length, semantoryta_value** out);
/* 사람이 읽는 표현 (디버그). *out 은 semantoryta_string_free */
SEMANTORYTA_API semantoryta_status semantoryta_value_to_display_string(const semantoryta_value* value, char** out);

#ifdef __cplusplus
}
#endif

#endif /* SEMANTORYTA_H */
