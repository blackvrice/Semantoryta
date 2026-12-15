# 설치 · export — 빌드 트리와 설치 트리가 같은 타깃 이름 (Semantoryta::<Module>) 을 쓴다 (Axiontela 와 같은 규칙).
#
# 컴포넌트:
#   Development           헤더 · 정적 라이브러리 · CMake 패키지 · 라이선스 · 문서
#   Runtime               semantoryta_c 공유 라이브러리 (C ABI)
#   Tools                 semantoryta CLI · semantoryta-worker
#   Backend<Name>         백엔드 헤더 (라이브러리는 Development 에 — 켜진 백엔드만 들어간다)
#   Symbols               MSVC 디버그 심볼

set(SEMANTORYTA_CMAKE_INSTALL_DIR "${CMAKE_INSTALL_LIBDIR}/cmake/Semantoryta")
get_property(_semantoryta_targets GLOBAL PROPERTY SEMANTORYTA_EXPORT_TARGETS)

install(TARGETS ${_semantoryta_targets}
    EXPORT SemantorytaTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}" COMPONENT Development
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}" COMPONENT Runtime
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}" COMPONENT Runtime
    INCLUDES DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

install(DIRECTORY "${PROJECT_SOURCE_DIR}/include/semantoryta" DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
    COMPONENT Development FILES_MATCHING PATTERN "*.hpp" PATTERN "*.h")
install(FILES "${SEMANTORYTA_GENERATED_INCLUDE_DIR}/semantoryta/core/Version.hpp"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/semantoryta/core" COMPONENT Development)

if(MSVC)
    install(DIRECTORY "${PROJECT_BINARY_DIR}/pdb/$<CONFIG>/" DESTINATION "${CMAKE_INSTALL_LIBDIR}" COMPONENT Symbols
        FILES_MATCHING PATTERN "*.pdb")
    install(FILES $<TARGET_PDB_FILE:SemantorytaFFI> DESTINATION "${CMAKE_INSTALL_BINDIR}" COMPONENT Symbols OPTIONAL)
endif()

install(EXPORT SemantorytaTargets
    NAMESPACE Semantoryta::
    DESTINATION "${SEMANTORYTA_CMAKE_INSTALL_DIR}"
    COMPONENT Development)

set(SEMANTORYTA_INSTALLED_BACKENDS ${SEMANTORYTA_BACKENDS})
# 이 패키지가 빌드된 Axiontela 버전 — SemantorytaDependency.cmake 가 소비자 잠금 파일의 sdks.Axiontela 와 맞춘다
if(Axiontela_VERSION)
    set(SEMANTORYTA_AXIONTELA_VERSION "${Axiontela_VERSION}")
else()
    file(READ "${PROJECT_SOURCE_DIR}/axiontela.lock.json" _sm_lock)
    string(JSON SEMANTORYTA_AXIONTELA_VERSION GET "${_sm_lock}" sdks Axiontela version)
endif()
configure_package_config_file(cmake/SemantorytaConfig.cmake.in
    "${PROJECT_BINARY_DIR}/SemantorytaConfig.cmake"
    INSTALL_DESTINATION "${SEMANTORYTA_CMAKE_INSTALL_DIR}")
# 0.x: MINOR 가 같아야 호환 (Axiontela 와 같은 규칙)
write_basic_package_version_file("${PROJECT_BINARY_DIR}/SemantorytaConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMinorVersion)
install(FILES
    "${PROJECT_BINARY_DIR}/SemantorytaConfig.cmake"
    "${PROJECT_BINARY_DIR}/SemantorytaConfigVersion.cmake"
    "${PROJECT_SOURCE_DIR}/cmake/AxiontelaDependency.cmake"
    "${PROJECT_SOURCE_DIR}/axiontela.lock.json"
    DESTINATION "${SEMANTORYTA_CMAKE_INSTALL_DIR}"
    COMPONENT Development)
# 소비자 저장소에 복사해 둘 연결 도구 (다른 SDK 패키지와 같은 자리 — lib/cmake/<SDK>/consumer/)
install(FILES
    "${PROJECT_SOURCE_DIR}/cmake/SemantorytaDependency.cmake"
    "${PROJECT_SOURCE_DIR}/cmake/AxiontelaDependency.cmake"
    DESTINATION "${SEMANTORYTA_CMAKE_INSTALL_DIR}/consumer"
    COMPONENT Development)

install(FILES LICENSE DESTINATION "." COMPONENT Development)
install(FILES THIRD_PARTY_NOTICES.md DESTINATION "." COMPONENT Development OPTIONAL)
install(DIRECTORY docs/ DESTINATION "docs" COMPONENT Development OPTIONAL)

# tools/package.cmake 가 읽는 패키지 식별 정보 (Axiontela 패키지 이름 규칙과 같다)
if(WIN32)
    set(_sm_os windows)
elseif(APPLE)
    set(_sm_os macos)
else()
    set(_sm_os linux)
endif()
string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" _sm_arch)
if(_sm_arch MATCHES "^(amd64|x86_64|x64)$")
    set(_sm_arch x64)
elseif(_sm_arch MATCHES "^(arm64|aarch64)$")
    set(_sm_arch arm64)
endif()
if(APPLE AND CMAKE_OSX_ARCHITECTURES)
    set(_sm_arch "${CMAKE_OSX_ARCHITECTURES}")
endif()
if(MSVC)
    set(_sm_cc msvc)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    set(_sm_cc clang)
else()
    set(_sm_cc gcc)
endif()
file(WRITE "${PROJECT_BINARY_DIR}/CMakeFiles/semantoryta-package-info.txt"
"VERSION=${PROJECT_VERSION}
PLATFORM=${_sm_os}-${_sm_arch}-${_sm_cc}
ABI_TAG=${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}
C_ABI=1
PLUGIN_ABI=1
GIT_COMMIT=${SEMANTORYTA_GIT_COMMIT}
BACKENDS=${SEMANTORYTA_BACKENDS}
COMPILER=${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}
")
