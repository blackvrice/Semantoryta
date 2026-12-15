cmake_minimum_required(VERSION 3.28)
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" _semantoryta_version LIMIT_COUNT 1)
project(Semantoryta VERSION ${_semantoryta_version}
    DESCRIPTION "Cross-platform C++23 multi-language scripting & runtime SDK"
    LANGUAGES C CXX)

# Semantoryta — 독립 다중 언어 스크립트 실행 · 관리 SDK. docs/ARCHITECTURE.md
#
# 타깃 (실제로 따로 쓸 수 있는 것만):
#   Semantoryta::Core                 Value · Type · Diagnostics · Permission · Resource · Event · Serialization
#   Semantoryta::Runtime              Backend 인터페이스 · Runtime · Context · Instance · Lifecycle · Binding · Reflection ·
#                                     Module · Package · Scheduler · HotReload · Debugger · Profiler · Bytecode · Plugin
#   Semantoryta::Isolation            Worker 프로세스 격리 (Windows Job Object · POSIX rlimit)
#   Semantoryta::FFI                  C ABI (semantoryta.h) — 공유 라이브러리 semantoryta_c
#   Semantoryta::BackendLua           Lua 5.4 (선택 — SEMANTORYTA_BACKEND_LUA)
#   Semantoryta::BackendSandboxScript Sandbox 의 제한형 TypeScript (SandboxScript) 백엔드 (선택)
#   Semantoryta::SandboxScriptLanguage SandboxScript 언어 · VM (<semantoryta/sbs/...>, 네임스페이스 semantoryta::sbs)
#   Semantoryta::SandboxScriptProfile  [이전 중] Sandbox 게임 API 표 — Sandbox 로 옮겨 갈 데이터
#   Semantoryta::BackendNova          Nova CLI 연동 (프로세스 밖 — 선택)
#   Semantoryta::Semantoryta          위의 켜진 것 전부
#
# Axiontela 는 필수 의존성 — cmake/AxiontelaDependency.cmake (PACKAGE 기본 · SYSTEM · SOURCE).

set(SEMANTORYTA_IS_TOP_LEVEL ${PROJECT_IS_TOP_LEVEL})
option(SEMANTORYTA_BUILD_TESTS "Build Semantoryta tests" ${SEMANTORYTA_IS_TOP_LEVEL})
option(SEMANTORYTA_BUILD_EXAMPLES "Build Semantoryta examples" ${SEMANTORYTA_IS_TOP_LEVEL})
option(SEMANTORYTA_BUILD_BENCHMARKS "Build Semantoryta benchmarks" ${SEMANTORYTA_IS_TOP_LEVEL})
option(SEMANTORYTA_BUILD_TOOLS "Build the semantoryta CLI and script worker" ON)
option(SEMANTORYTA_INSTALL "Generate install rules" ON)
option(SEMANTORYTA_WARNINGS_AS_ERRORS "Treat warnings as errors" OFF)
option(SEMANTORYTA_ENABLE_SANITIZERS "ASan (+UBSan on GCC/Clang)" OFF)
option(SEMANTORYTA_ENABLE_TSAN "ThreadSanitizer (GCC/Clang)" OFF)
option(SEMANTORYTA_BACKEND_LUA "Build the Lua 5.4 backend (downloads pinned Lua sources)" ON)
option(SEMANTORYTA_BACKEND_SANDBOXSCRIPT "Build the SandboxScript (restricted TypeScript) backend" ON)
option(SEMANTORYTA_BACKEND_NOVA "Build the Nova CLI backend (out-of-process)" ON)
set(SEMANTORYTA_AXIONTELA_MODE "PACKAGE" CACHE STRING "Axiontela dependency mode: PACKAGE | SYSTEM | SOURCE")
set(SEMANTORYTA_AXIONTELA_SOURCE_DIR "${PROJECT_SOURCE_DIR}/../Axiontela" CACHE PATH "Axiontela checkout (SOURCE mode)")
set(SEMANTORYTA_LUA_SOURCE_DIR "" CACHE PATH "Use this Lua 5.4 source tree instead of downloading the pinned one")

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
include(cmake/SemantorytaCompilerSettings.cmake)
include(cmake/AxiontelaDependency.cmake)

find_package(Threads REQUIRED)
set(SEMANTORYTA_AXIONTELA_COMPONENTS Base Diagnostics Utility Text Plugin Random Serialization)
axiontela_dependency(
    MODE ${SEMANTORYTA_AXIONTELA_MODE}
    LOCKFILE "${PROJECT_SOURCE_DIR}/axiontela.lock.json"
    SOURCE_DIR "${SEMANTORYTA_AXIONTELA_SOURCE_DIR}"
    COMPONENTS ${SEMANTORYTA_AXIONTELA_COMPONENTS})

# --- 버전 헤더 ---------------------------------------------------------------
set(SEMANTORYTA_GENERATED_INCLUDE_DIR "${PROJECT_BINARY_DIR}/generated/include")
if(NOT DEFINED SEMANTORYTA_GIT_COMMIT)
    find_package(Git QUIET)
    set(SEMANTORYTA_GIT_COMMIT "unknown")
    if(GIT_FOUND AND EXISTS "${PROJECT_SOURCE_DIR}/.git")
        execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse HEAD WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
            OUTPUT_VARIABLE SEMANTORYTA_GIT_COMMIT OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
        if(NOT SEMANTORYTA_GIT_COMMIT)
            set(SEMANTORYTA_GIT_COMMIT "unknown")
        endif()
    endif()
endif()
configure_file(cmake/Version.hpp.in "${SEMANTORYTA_GENERATED_INCLUDE_DIR}/semantoryta/core/Version.hpp" @ONLY)

function(semantoryta_library_setup t export_name)
    add_library(Semantoryta::${export_name} ALIAS ${t})
    set_target_properties(${t} PROPERTIES EXPORT_NAME ${export_name} OUTPUT_NAME ${t})
    if(MSVC)
        set_target_properties(${t} PROPERTIES
            COMPILE_PDB_NAME ${t}
            COMPILE_PDB_NAME_DEBUG ${t}d
            COMPILE_PDB_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/pdb/$<CONFIG>")
    endif()
    target_include_directories(${t} PUBLIC
        "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>"
        "$<BUILD_INTERFACE:${SEMANTORYTA_GENERATED_INCLUDE_DIR}>"
        "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
    target_include_directories(${t} PRIVATE "${PROJECT_SOURCE_DIR}/src")
    target_compile_features(${t} PUBLIC cxx_std_23)
    target_link_libraries(${t} PRIVATE $<BUILD_INTERFACE:semantoryta_warnings>)
    set_property(GLOBAL APPEND PROPERTY SEMANTORYTA_EXPORT_TARGETS ${t})
endfunction()

# --- Core ---------------------------------------------------------------------
add_library(SemantorytaCore
    src/core/Error.cpp
    src/core/Version.cpp
    src/value/Value.cpp
    src/type/TypeRegistry.cpp
    src/diagnostics/Diagnostic.cpp
    src/permission/Permission.cpp
    src/resource/ResourceLimits.cpp
    src/event/EventBus.cpp
    src/serialization/ValueSerializer.cpp
    src/serialization/Json.cpp)
semantoryta_library_setup(SemantorytaCore Core)
target_link_libraries(SemantorytaCore PUBLIC Axiontela::Base PRIVATE Axiontela::Utility Axiontela::Text)

# --- Runtime ------------------------------------------------------------------
add_library(SemantorytaRuntime
    src/backend/Backend.cpp
    src/binding/Binding.cpp
    src/binding/ObjectRegistry.cpp
    src/reflection/Generators.cpp
    src/module/ModuleResolver.cpp
    src/package/PackageManifest.cpp
    src/lifecycle/Lifecycle.cpp
    src/runtime/Runtime.cpp
    src/runtime/Context.cpp
    src/runtime/ScriptInstance.cpp
    src/scheduler/Scheduler.cpp
    src/hot_reload/HotReload.cpp
    src/profiler/Profiler.cpp
    src/debugger/Debugger.cpp
    src/bytecode/BytecodeCache.cpp
    src/plugin/BackendPlugin.cpp)
semantoryta_library_setup(SemantorytaRuntime Runtime)
target_link_libraries(SemantorytaRuntime
    PUBLIC SemantorytaCore Threads::Threads
    PRIVATE Axiontela::Utility Axiontela::Plugin Axiontela::Diagnostics)

# --- Isolation ----------------------------------------------------------------
add_library(SemantorytaIsolation src/isolation/WorkerProtocol.cpp src/isolation/Worker.cpp src/isolation/IsolationPolicy.cpp)
if(WIN32)
    target_sources(SemantorytaIsolation PRIVATE src/isolation/windows/WorkerProcess.cpp)
else()
    target_sources(SemantorytaIsolation PRIVATE src/isolation/posix/WorkerProcess.cpp)
endif()
semantoryta_library_setup(SemantorytaIsolation Isolation)
target_link_libraries(SemantorytaIsolation PUBLIC SemantorytaCore PRIVATE Threads::Threads)
if(WIN32)
    target_link_libraries(SemantorytaIsolation PRIVATE advapi32)
endif()

# --- Backends -----------------------------------------------------------------
set(SEMANTORYTA_BACKENDS "")
if(SEMANTORYTA_BACKEND_LUA)
    add_subdirectory(backends/lua)
endif()
if(SEMANTORYTA_BACKEND_SANDBOXSCRIPT)
    add_subdirectory(backends/sandbox_ts)
endif()
if(SEMANTORYTA_BACKEND_NOVA)
    add_subdirectory(backends/nova)
endif()

# --- 모든 켜진 백엔드를 등록하는 도우미 (registerBuiltinBackends) ---------------
add_library(SemantorytaBuiltinBackends src/backend/BuiltinBackends.cpp)
semantoryta_library_setup(SemantorytaBuiltinBackends BuiltinBackends)
target_link_libraries(SemantorytaBuiltinBackends PUBLIC SemantorytaRuntime)
foreach(b IN LISTS SEMANTORYTA_BACKENDS)
    target_link_libraries(SemantorytaBuiltinBackends PUBLIC SemantorytaBackend${b})
    string(TOUPPER "${b}" bu)
    target_compile_definitions(SemantorytaBuiltinBackends PRIVATE SEMANTORYTA_HAS_BACKEND_${bu}=1)
endforeach()
if(SEMANTORYTA_SBS_HAS_SANDBOX_PROFILE)
    # [이전 중] Sandbox 게임 API 프로필 — Sandbox 가 Semantoryta 패키지로 옮기면 Sandbox 쪽이 자기 프로필을 준다
    target_link_libraries(SemantorytaBuiltinBackends PUBLIC SemantorytaSandboxScriptProfile)
    target_compile_definitions(SemantorytaBuiltinBackends PRIVATE SEMANTORYTA_HAS_SBS_SANDBOX_PROFILE=1)
endif()

# --- C ABI --------------------------------------------------------------------
add_library(SemantorytaFFI SHARED src/ffi/CApi.cpp)
semantoryta_library_setup(SemantorytaFFI FFI)
set_target_properties(SemantorytaFFI PROPERTIES OUTPUT_NAME semantoryta_c C_VISIBILITY_PRESET hidden
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON WINDOWS_EXPORT_ALL_SYMBOLS OFF)
target_compile_definitions(SemantorytaFFI PRIVATE SEMANTORYTA_C_BUILD=1)
target_link_libraries(SemantorytaFFI PRIVATE SemantorytaBuiltinBackends)

# --- Semantoryta::Semantoryta --------------------------------------------------
add_library(SemantorytaAll INTERFACE)
add_library(Semantoryta::Semantoryta ALIAS SemantorytaAll)
set_target_properties(SemantorytaAll PROPERTIES EXPORT_NAME Semantoryta)
target_link_libraries(SemantorytaAll INTERFACE SemantorytaCore SemantorytaRuntime SemantorytaIsolation
    SemantorytaBuiltinBackends)
set_property(GLOBAL APPEND PROPERTY SEMANTORYTA_EXPORT_TARGETS SemantorytaAll)

message(STATUS "Semantoryta ${PROJECT_VERSION}: backends = ${SEMANTORYTA_BACKENDS}")

if(SEMANTORYTA_BUILD_TOOLS)
    add_subdirectory(tools)
endif()
if(SEMANTORYTA_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
if(SEMANTORYTA_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()
if(SEMANTORYTA_BUILD_BENCHMARKS)
    add_subdirectory(benchmarks)
endif()
if(SEMANTORYTA_INSTALL)
    include(cmake/SemantorytaInstall.cmake)
endif()
