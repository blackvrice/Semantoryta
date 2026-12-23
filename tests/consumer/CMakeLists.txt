# 독립 소비자 프로젝트 — Semantoryta 소스 없이 설치된 바이너리 패키지만으로 빌드한다 (예제 25: Binary Package Consumer).
#   cmake -S tests/consumer -B build/consumer -DCMAKE_PREFIX_PATH=<semantoryta install prefix>
cmake_minimum_required(VERSION 3.28)
project(SemantorytaConsumer LANGUAGES C CXX)

# Axiontela 는 Semantoryta 정적 라이브러리의 링크 의존성 — Semantoryta 패키지가 함께 설치한 잠금 파일 · 도구로 받는다
find_path(_sm_cmake_dir SemantorytaConfig.cmake PATH_SUFFIXES lib/cmake/Semantoryta REQUIRED)
include("${_sm_cmake_dir}/AxiontelaDependency.cmake")
axiontela_dependency(MODE PACKAGE LOCKFILE "${_sm_cmake_dir}/axiontela.lock.json")

find_package(Semantoryta 0.3 CONFIG REQUIRED COMPONENTS Lua)
message(STATUS "Semantoryta ${Semantoryta_VERSION} backends: ${Semantoryta_BACKENDS}")

add_executable(consumer main.cpp)
target_link_libraries(consumer PRIVATE Semantoryta::Semantoryta)
target_compile_features(consumer PRIVATE cxx_std_23)

add_executable(consumer_c main.c)
target_link_libraries(consumer_c PRIVATE Semantoryta::FFI)

# SandboxScript 언어 헤더 (<semantoryta/sbs/...>) 가 패키지에 들어 있고 호스트 프로필 API 를 쓸 수 있는가
if("SandboxScript" IN_LIST Semantoryta_BACKENDS)
    add_executable(consumer_sbs main_sbs.cpp)
    target_link_libraries(consumer_sbs PRIVATE Semantoryta::Semantoryta)
    target_compile_features(consumer_sbs PRIVATE cxx_std_23)
endif()
