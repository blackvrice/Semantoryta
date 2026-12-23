# Lua 5.4 백엔드 (Semantoryta::BackendLua). docs/BACKENDS.md "Lua".
#
# Lua 원본: lua.org 공식 배포본 5.4.7 (MIT). 저장소에 넣지 않고 FetchContent 로 받으며 SHA-256 으로 고정한다.
# 오프라인 빌드: -DSEMANTORYTA_LUA_SOURCE_DIR=<lua-5.4.7 폴더> (src/lua.h 가 있는 폴더의 부모).
#
# Lua 를 C++ 로 컴파일한다: lua_error 가 longjmp 대신 C++ 예외를 던지므로 네이티브 바인딩 (C++) 프레임의 소멸자가
# 실행된다. 백엔드는 lua.hpp (extern "C") 가 아니라 lua.h 를 포함한다 (C++ 링키지가 맞도록).

set(SEMANTORYTA_LUA_VERSION 5.4.7)
set(SEMANTORYTA_LUA_URL "https://www.lua.org/ftp/lua-5.4.7.tar.gz")
set(SEMANTORYTA_LUA_SHA256 9fbf5e28ef86c69858f6d3d34eccc32e911c1a28b4120ff3e84aaa70cfbf1e30)

if(SEMANTORYTA_LUA_SOURCE_DIR)
    set(lua_root "${SEMANTORYTA_LUA_SOURCE_DIR}")
else()
    include(FetchContent)
    FetchContent_Declare(semantoryta_lua
        URL "${SEMANTORYTA_LUA_URL}"
        URL_HASH SHA256=${SEMANTORYTA_LUA_SHA256}
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_GetProperties(semantoryta_lua)
    if(NOT semantoryta_lua_POPULATED)
        FetchContent_Populate(semantoryta_lua)
    endif()
    set(lua_root "${semantoryta_lua_SOURCE_DIR}")
endif()
if(NOT EXISTS "${lua_root}/src/lua.h")
    message(FATAL_ERROR "Lua sources not found at ${lua_root} (expected src/lua.h)")
endif()

# 인터프리터 · 컴파일러 실행 파일 (lua.c · luac.c) 은 넣지 않는다. 표준 라이브러리는 모두 컴파일하되 컨텍스트가 신뢰
# 수준에 따라 골라 연다 (io · os · package · debug 는 Trusted 만).
set(lua_core lapi lcode lctype ldebug ldo ldump lfunc lgc llex lmem lobject lopcodes lparser lstate lstring ltable
    ltm lundump lvm lzio linit lauxlib lbaselib lcorolib ldblib liolib lmathlib loadlib loslib lstrlib ltablib lutf8lib)
set(lua_sources "")
foreach(f IN LISTS lua_core)
    list(APPEND lua_sources "${lua_root}/src/${f}.c")
endforeach()
set_source_files_properties(${lua_sources} PROPERTIES LANGUAGE CXX)

add_library(semantoryta_lua54 STATIC ${lua_sources} src/LuaSeed.cpp)
set_target_properties(semantoryta_lua54 PROPERTIES LINKER_LANGUAGE CXX POSITION_INDEPENDENT_CODE ON
    EXPORT_NAME Lua54 OUTPUT_NAME semantoryta_lua54)
if(MSVC)
    set_target_properties(semantoryta_lua54 PROPERTIES
        COMPILE_PDB_NAME semantoryta_lua54 COMPILE_PDB_NAME_DEBUG semantoryta_lua54d
        COMPILE_PDB_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/pdb/$<CONFIG>")
    # C 소스를 C++ 로 (/TP), 경고 끄기 (외부 코드)
    target_compile_options(semantoryta_lua54 PRIVATE /TP /w /EHsc)
else()
    target_compile_options(semantoryta_lua54 PRIVATE -x c++ -w)
    if(UNIX AND NOT APPLE)
        target_compile_definitions(semantoryta_lua54 PRIVATE LUA_USE_LINUX)
    elseif(APPLE)
        target_compile_definitions(semantoryta_lua54 PRIVATE LUA_USE_MACOSX)
    endif()
endif()
# 문자열 해시 씨앗을 런타임이 정한다 (결정적 모드 = 고정, 그 밖 = 무작위) — semantoryta_lua_config.h
set(lua_cfg "${CMAKE_CURRENT_SOURCE_DIR}/src/semantoryta_lua_config.h")
if(MSVC)
    target_compile_options(semantoryta_lua54 PRIVATE "/FI${lua_cfg}")
else()
    target_compile_options(semantoryta_lua54 PRIVATE -include "${lua_cfg}")
endif()
target_compile_features(semantoryta_lua54 PRIVATE cxx_std_17)
target_include_directories(semantoryta_lua54 SYSTEM PUBLIC "$<BUILD_INTERFACE:${lua_root}/src>")

add_library(SemantorytaBackendLua src/LuaBackend.cpp)
semantoryta_library_setup(SemantorytaBackendLua BackendLua)
target_include_directories(SemantorytaBackendLua PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
target_link_libraries(SemantorytaBackendLua PUBLIC SemantorytaRuntime PRIVATE semantoryta_lua54)
if(MSVC)
    target_compile_options(SemantorytaBackendLua PRIVATE "/FI${lua_cfg}")
else()
    target_compile_options(SemantorytaBackendLua PRIVATE -include "${lua_cfg}")
endif()
target_compile_definitions(SemantorytaBackendLua PRIVATE SEMANTORYTA_LUA_VERSION_STRING="${SEMANTORYTA_LUA_VERSION}")

install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR} COMPONENT BackendLua)
install(FILES "${lua_root}/LICENSE" DESTINATION "${CMAKE_INSTALL_DATADIR}/semantoryta/licenses" RENAME Lua-LICENSE.txt
    OPTIONAL)
install(FILES "${lua_root}/doc/readme.html" DESTINATION "${CMAKE_INSTALL_DATADIR}/semantoryta/licenses"
    RENAME Lua-readme.html OPTIONAL)

set_property(GLOBAL APPEND PROPERTY SEMANTORYTA_EXPORT_TARGETS semantoryta_lua54)
list(APPEND SEMANTORYTA_BACKENDS Lua)
set(SEMANTORYTA_BACKENDS ${SEMANTORYTA_BACKENDS} PARENT_SCOPE)
