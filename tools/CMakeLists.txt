# 도구: semantoryta (CLI) · semantoryta-worker (격리 Worker 프로세스)

add_executable(semantoryta_worker script_worker/main.cpp)
set_target_properties(semantoryta_worker PROPERTIES OUTPUT_NAME semantoryta-worker)
target_link_libraries(semantoryta_worker PRIVATE SemantorytaIsolation SemantorytaBuiltinBackends semantoryta_warnings)

add_executable(semantoryta_cli cli/main.cpp)
set_target_properties(semantoryta_cli PROPERTIES OUTPUT_NAME semantoryta)
target_link_libraries(semantoryta_cli PRIVATE SemantorytaBuiltinBackends SemantorytaIsolation semantoryta_warnings)
add_dependencies(semantoryta_cli semantoryta_worker)

if(SEMANTORYTA_INSTALL)
    install(TARGETS semantoryta_cli semantoryta_worker RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT Tools)
endif()
