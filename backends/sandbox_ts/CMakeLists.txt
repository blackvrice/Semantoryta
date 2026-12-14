# SandboxScript 백엔드 — Sandbox (blackvrice/Sandbox, script/) 의 제한형 TypeScript 컴파일러 · VM 을 이전한 것.
# vendor/ 는 Sandbox 원본 그대로 (출처 · 커밋은 vendor/README.md), compat/ 는 foundation/* 를 Axiontela 로 잇는 shim.
# 원본을 고치지 않는다 — Semantoryta 쪽 어댑터는 src/SandboxScriptBackend.cpp.

file(GLOB_RECURSE _sbs_vendor_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/vendor/script/*.cpp")
add_library(semantoryta_sandboxscript_vm STATIC ${_sbs_vendor_sources})
target_include_directories(semantoryta_sandboxscript_vm
    PUBLIC
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/vendor>"
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/compat>")
target_compile_features(semantoryta_sandboxscript_vm PUBLIC cxx_std_23)
target_link_libraries(semantoryta_sandboxscript_vm PUBLIC Axiontela::Base Axiontela::Utility Axiontela::Text Axiontela::Diagnostics)
# Sandbox 의 sbx_simulation_flags 와 같은 부동소수 규칙 (같은 바이너리 안 결정론)
if(MSVC)
    target_compile_options(semantoryta_sandboxscript_vm PRIVATE /fp:precise /utf-8 /permissive- /Zc:__cplusplus /W3)
else()
    target_compile_options(semantoryta_sandboxscript_vm PRIVATE -ffp-contract=off -fno-fast-math)
endif()
set_target_properties(semantoryta_sandboxscript_vm PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(SemantorytaBackendSandboxScript src/SandboxScriptBackend.cpp)
semantoryta_library_setup(SemantorytaBackendSandboxScript BackendSandboxScript)
target_include_directories(SemantorytaBackendSandboxScript PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>" "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
target_link_libraries(SemantorytaBackendSandboxScript PUBLIC SemantorytaRuntime PRIVATE semantoryta_sandboxscript_vm)

if(SEMANTORYTA_INSTALL)
    install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR} COMPONENT BackendSandboxScript)
endif()
set_target_properties(semantoryta_sandboxscript_vm PROPERTIES EXPORT_NAME SandboxScriptVM)
set_property(GLOBAL APPEND PROPERTY SEMANTORYTA_EXPORT_TARGETS semantoryta_sandboxscript_vm)
set(SEMANTORYTA_BACKENDS ${SEMANTORYTA_BACKENDS} SandboxScript PARENT_SCOPE)
