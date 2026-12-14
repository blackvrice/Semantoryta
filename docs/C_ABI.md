# C ABI (`semantoryta.h`) 와 플러그인 ABI (`semantoryta_plugin.h`)

## 규칙

- 불투명 핸들: `semantoryta_runtime`, `semantoryta_context`, `semantoryta_value`.
- 반환: `semantoryta_status` (0 = OK, 나머지는 C++ `ErrorCode` 와 같은 번호). 실패하면 스레드별 마지막 오류
  `semantoryta_last_error()` (UTF-8, 다음 호출까지 유효).
- 버전: `semantoryta_abi_version()` == `SEMANTORYTA_ABI_VERSION` (1). 설정 구조체는 첫 필드 `struct_size` — 옛 크기를 보내도
  모르는 필드는 기본값으로 (앞으로 필드를 덧붙일 수 있다).
- 소유권: `*_create`/`*_clone` 으로 받은 값은 호출자가 `semantoryta_value_destroy`. `semantoryta_value_as_string` 의 포인터는
  값이 살아 있는 동안만. `char*` 결과 (`to_json` 등) 는 `semantoryta_string_free`.
- 문자열: UTF-8 (검증 — 잘못된 바이트는 거부), 길이를 따로 받는 함수는 NUL 을 요구하지 않는다.
- 예외: C++ 예외는 경계를 넘지 않는다 (모든 진입점이 잡아 `SEMANTORYTA_ERROR_INTERNAL`).
- 스레드: 한 runtime 의 설정 함수 (`function_register`, `backend_register_plugin`) 는 컨텍스트를 만들기 전에 한 스레드에서.
  한 context 는 한 번에 한 스레드. `semantoryta_runtime_interrupt` · `context_interrupt` 는 어느 스레드에서나.
- STL 형식을 노출하지 않는다.

## 함수 묶음

라이브러리 (`abi_version`, `version_string`, `last_error`, `last_error_code`, `clear_error`, `set_error`, `string_free`) ·
런타임 (`runtime_config`, `runtime_create`, `runtime_create_default`, `runtime_destroy`, `runtime_update`, `runtime_interrupt`,
`runtime_get_statistics`) · 백엔드 (`backend_count`, `backend_name`, `backend_get_capabilities`, `backend_register_plugin`) ·
네이티브 함수 (`function_register` — 콜백 `semantoryta_native_fn`, 권한 이름) · 컨텍스트 (`context_config`, `context_create`,
`context_create_simple`, `context_destroy`, `context_interrupt`) · 스크립트 (`script_load`, `script_load_file`, `script_compile`,
`script_execute`, `script_unload`, `script_reload`) · 호출 · 전역 (`function_invoke`, `global_get`, `global_set`) ·
값 (`value_create_*`, `clone`, `destroy`, `type`, `as_*`, `size`, `array_get/push`, `map_get/set`, `to_json`, `from_json`,
`to_display_string`).

시험: `tests/c_abi/test_c_abi.c` (C11 로 컴파일 — 성공 · 오류 경로 · 잘못된 UTF-8 · NULL 핸들), 예제 `examples/c_abi.c`.

## 다른 언어

- Nova: `semantoryta generate-bindings --format nova` → `foreign c Semantoryta { … }` 선언 (`nova check` 통과 확인, 링크 ·
  호출은 미확인 — [NOVA_INTEGRATION.md](NOVA_INTEGRATION.md)).
- C# · Rust · Python · Lua (LuaJIT FFI): 같은 헤더로 P/Invoke · bindgen · ctypes · cffi 를 만들 수 있다 — 바인딩 패키지는 아직 없다.

## 플러그인 ABI v1

`semantoryta_plugin_entry(uint32_t host_abi)` 가 `semantoryta_plugin_backend_v1` 표 (struct_size · abi_version · 이름 · 능력 ·
함수 포인터) 를 돌려준다. 출력은 sink 콜백, 값은 SMV1 바이트 (참조 형식 금지). 호스트 네이티브 함수는
`host->call_native` 로만 — 호스트가 권한을 검사한다. 플러그인이 `ProcessIsolation` 능력을 주장해도 무시한다.
`loadBackendPlugin(path)` (동적) · `wrapStaticPlugin(table)` (정적). 네이티브 플러그인은 신뢰된 코드다 — 스크립트가 플러그인을
불러오는 API 는 없다. 시험: `tests/unit/test_tooling.cpp` (정적 플러그인).
