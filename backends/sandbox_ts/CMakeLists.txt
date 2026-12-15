# SandboxScript 백엔드 — Sandbox (blackvrice/Sandbox, script/) 의 제한형 TypeScript 언어 (컴파일러 · 검증기 · VM) 를
# Semantoryta 가 소유하는 형태로 옮긴 것. 출처 · 바꾼 점은 PROVENANCE.md.
#
#   Semantoryta::SandboxScriptLanguage   언어 + ABI 스키마 (공개 헤더 <semantoryta/sbs/...>, 네임스페이스 semantoryta::sbs)
#   Semantoryta::SandboxScriptProfile    Sandbox 게임 API 표 데이터 — [이전 중] Sandbox 로 옮겨 갈 것 (옵션으로 끈다)
#   Semantoryta::BackendSandboxScript    Semantoryta 백엔드 어댑터 (IScriptBackend)
option(SEMANTORYTA_SBS_SANDBOX_PROFILE "Build the transitional Sandbox game API profile (moves to Sandbox)" ON)

file(GLOB_RECURSE _sbs_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/sbs/*.cpp")
add_library(SemantorytaSandboxScriptLanguage STATIC ${_sbs_sources})
# semantoryta_library_setup 과 같되 경고 설정 (semantoryta_warnings · /WX) 은 걸지 않는다 — 옮긴 코드는 원본 경고 수준 /W3
add_library(Semantoryta::SandboxScriptLanguage ALIAS SemantorytaSandboxScriptLanguage)
set_target_properties(SemantorytaSandboxScriptLanguage PROPERTIES EXPORT_NAME SandboxScriptLanguage
    OUTPUT_NAME SemantorytaSandboxScriptLanguage)
if(MSVC)
    set_target_properties(SemantorytaSandboxScriptLanguage PROPERTIES
        COMPILE_PDB_NAME SemantorytaSandboxScriptLanguage COMPILE_PDB_NAME_DEBUG SemantorytaSandboxScriptLanguaged
        COMPILE_PDB_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/pdb/$<CONFIG>")
endif()
set_property(GLOBAL APPEND PROPERTY SEMANTORYTA_EXPORT_TARGETS SemantorytaSandboxScriptLanguage)
target_include_directories(SemantorytaSandboxScriptLanguage PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>" "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
target_compile_features(SemantorytaSandboxScriptLanguage PUBLIC cxx_std_23)
target_link_libraries(SemantorytaSandboxScriptLanguage
    PUBLIC Axiontela::Base Axiontela::Utility Axiontela::Text Axiontela::Diagnostics)
if(MSVC)
    target_compile_options(SemantorytaSandboxScriptLanguage PRIVATE /fp:precise /utf-8 /permissive- /Zc:__cplusplus /W3)
else()
    target_compile_options(SemantorytaSandboxScriptLanguage PRIVATE -ffp-contract=off -fno-fast-math)
endif()
set_target_properties(SemantorytaSandboxScriptLanguage PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(SemantorytaBackendSandboxScript src/SandboxScriptBackend.cpp)
semantoryta_library_setup(SemantorytaBackendSandboxScript BackendSandboxScript)
target_include_directories(SemantorytaBackendSandboxScript PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>" "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
target_link_libraries(SemantorytaBackendSandboxScript PUBLIC SemantorytaRuntime SemantorytaSandboxScriptLanguage)

if(SEMANTORYTA_SBS_SANDBOX_PROFILE)
    add_library(SemantorytaSandboxScriptProfile profiles/sandbox/SandboxProfile.cpp)
    semantoryta_library_setup(SemantorytaSandboxScriptProfile SandboxScriptProfile)
    target_link_libraries(SemantorytaSandboxScriptProfile PUBLIC SemantorytaSandboxScriptLanguage)
    if(MSVC)
        target_compile_options(SemantorytaSandboxScriptProfile PRIVATE /utf-8)
    endif()
    set(SEMANTORYTA_SBS_HAS_SANDBOX_PROFILE ON PARENT_SCOPE)
endif()

if(SEMANTORYTA_INSTALL)
    install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR} COMPONENT BackendSandboxScript
        PATTERN "profiles" EXCLUDE)
    if(SEMANTORYTA_SBS_SANDBOX_PROFILE)
        install(FILES include/semantoryta/sbs/profiles/SandboxProfile.hpp
            DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/semantoryta/sbs/profiles COMPONENT BackendSandboxScript)
    endif()
endif()
set(SEMANTORYTA_BACKENDS ${SEMANTORYTA_BACKENDS} SandboxScript PARENT_SCOPE)
