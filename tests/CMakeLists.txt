# Semantoryta 시험 — doctest 단위 · 통합 시험 + 순수 C 로 된 C ABI 시험
set(_unit_sources main.cpp unit/test_core.cpp unit/test_tooling.cpp unit/test_isolation.cpp unit/test_v04_features.cpp)
if(SEMANTORYTA_BACKEND_LUA)
    list(APPEND _unit_sources unit/test_lua_runtime.cpp unit/test_v03_features.cpp)
endif()
if(SEMANTORYTA_BACKEND_SANDBOXSCRIPT AND SEMANTORYTA_SBS_HAS_SANDBOX_PROFILE)
    list(APPEND _unit_sources unit/test_sandboxscript.cpp)
endif()
if(SEMANTORYTA_BACKEND_NOVA)
    list(APPEND _unit_sources unit/test_nova.cpp)
endif()
add_executable(semantoryta_tests ${_unit_sources})
target_include_directories(semantoryta_tests PRIVATE third_party)
target_link_libraries(semantoryta_tests PRIVATE SemantorytaAll SemantorytaIsolation semantoryta_warnings Axiontela::Utility)
target_compile_definitions(semantoryta_tests PRIVATE
    SEMANTORYTA_TEST_WORKER="$<TARGET_FILE:semantoryta_worker>"
    SEMANTORYTA_SBS_SOURCE_DIR="${PROJECT_SOURCE_DIR}/backends/sandbox_ts")
if(TARGET semantoryta_worker)
    add_dependencies(semantoryta_tests semantoryta_worker)
endif()
add_test(NAME semantoryta_tests COMMAND semantoryta_tests)

# C ABI — C11 컴파일러로 (C++ 가 새지 않는지)
add_executable(semantoryta_c_abi_test c_abi/test_c_abi.c)
set_target_properties(semantoryta_c_abi_test PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)
target_link_libraries(semantoryta_c_abi_test PRIVATE SemantorytaFFI)
target_include_directories(semantoryta_c_abi_test PRIVATE "${PROJECT_SOURCE_DIR}/include")
if(SEMANTORYTA_ENABLE_SANITIZERS AND NOT MSVC)
    # UBSan 의 C++ 런타임 (vptr 검사) 은 C++ 링커 드라이버만 넣는다
    set_target_properties(semantoryta_c_abi_test PROPERTIES LINKER_LANGUAGE CXX)
endif()
add_test(NAME semantoryta_c_abi COMMAND semantoryta_c_abi_test)
if(WIN32)
    # semantoryta_c.dll 을 시험 옆으로
    add_custom_command(TARGET semantoryta_c_abi_test POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:SemantorytaFFI> $<TARGET_FILE_DIR:semantoryta_c_abi_test>)
endif()
