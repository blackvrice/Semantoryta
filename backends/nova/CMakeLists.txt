# Nova 백엔드 — Nova 컴파일러 CLI (nova check · nova run) 를 프로세스 밖에서 부른다. Nova 를 다시 구현하지 않는다.
# Nova 에 임베딩 API 가 생기면 같은 IScriptBackend 뒤에서 바꾼다 (docs/NOVA_INTEGRATION.md).
add_library(SemantorytaBackendNova src/NovaBackend.cpp src/ChildProcess.cpp)
semantoryta_library_setup(SemantorytaBackendNova BackendNova)
target_include_directories(SemantorytaBackendNova PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
target_link_libraries(SemantorytaBackendNova PUBLIC SemantorytaRuntime PRIVATE Threads::Threads)
if(SEMANTORYTA_INSTALL)
    install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR} COMPONENT BackendNova)
endif()
set(SEMANTORYTA_BACKENDS ${SEMANTORYTA_BACKENDS} Nova PARENT_SCOPE)
