# 도구: semantoryta (CLI) · semantoryta-worker (격리 Worker 프로세스)

add_executable(semantoryta_worker script_worker/main.cpp)
set_target_properties(semantoryta_worker PROPERTIES OUTPUT_NAME semantoryta-worker)
target_link_libraries(semantoryta_worker PRIVATE SemantorytaIsolation SemantorytaBuiltinBackends semantoryta_warnings)

if(MSVC AND SEMANTORYTA_ENABLE_SANITIZERS)
    # Worker 는 최소 환경 (PATH 없음) 으로 뜨므로 ASan 런타임 DLL 이 실행 파일 옆에 있어야 한다
    get_filename_component(_smtr_cl_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
    file(GLOB _smtr_asan_dlls "${_smtr_cl_dir}/clang_rt.asan_dynamic-*.dll")
    if(_smtr_asan_dlls)
        add_custom_command(TARGET semantoryta_worker POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_smtr_asan_dlls} $<TARGET_FILE_DIR:semantoryta_worker>)
    endif()
endif()

add_executable(semantoryta_cli cli/main.cpp)
set_target_properties(semantoryta_cli PROPERTIES OUTPUT_NAME semantoryta)
target_link_libraries(semantoryta_cli PRIVATE SemantorytaBuiltinBackends SemantorytaIsolation semantoryta_warnings)
add_dependencies(semantoryta_cli semantoryta_worker)

if(SEMANTORYTA_INSTALL)
    install(TARGETS semantoryta_cli semantoryta_worker RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT Tools)
endif()
