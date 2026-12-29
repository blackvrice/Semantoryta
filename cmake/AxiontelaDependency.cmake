# AxiontelaDependency.cmake — 소비자 프로젝트가 Axiontela 를 연결하는 도구 (소비자 저장소에 이 파일 하나를 복사해 둔다).
#
#   include(cmake/AxiontelaDependency.cmake)
#   axiontela_dependency(
#       MODE     PACKAGE                       # PACKAGE (기본 권장) | SYSTEM | SOURCE
#       LOCKFILE ${CMAKE_SOURCE_DIR}/axiontela.lock.json
#       SOURCE_DIR ../Axiontela                  # SOURCE 모드에서만
#       COMPONENTS Base IO Task)               # 선택 — 패키지에 있는지 확인한다
#   target_link_libraries(app PRIVATE Axiontela::IO)
#
# 세 모드 모두 같은 타깃 이름 (Axiontela::<Module>, Axiontela::Core) 을 만든다.
#
#   PACKAGE  잠금 파일에 적힌 버전 · 플랫폼 패키지를 받아 (또는 캐시에서) SHA-256 을 확인하고 find_package 한다.
#            최신 버전을 자동으로 받지 않는다 — 잠금 파일의 정확한 버전만. 버전 변경 = 잠금 파일 수정, 이전 버전 복구 =
#            잠금 파일을 되돌린다 (이전 버전은 캐시에 남아 있으면 다시 받지 않는다).
#   SYSTEM   이미 설치된 SDK (CMAKE_PREFIX_PATH · Axiontela_DIR) 를 find_package. 잠금 파일이 있으면 버전을 맞춰 본다.
#   SOURCE   로컬 Axiontela 저장소를 add_subdirectory (SDK 개발 · 디버깅용).
#
# 캐시: AXIONTELA_CACHE_DIR (캐시 변수 또는 환경 변수). 기본 Windows %LOCALAPPDATA%/axiontela/cache,
#       그 밖 $XDG_CACHE_HOME/axiontela · ~/.cache/axiontela. 구조: <cache>/<sdk>/<version>/<platform>/
#
# 잠금 파일 (axiontela.lock.json, format 1):
#   {
#     "format": 1,
#     "sdks": {
#       "Axiontela": {
#         "version": "0.1.0",
#         "packages": {
#           "windows-x64-msvc": { "url": "https://github.com/<owner>/Axiontela/releases/download/v0.1.0/Axiontela-0.1.0-windows-x64-msvc.zip",
#                                 "sha256": "<archive sha256>" }
#         }
#       }
#     }
#   }
#   url 은 https:// 또는 file:// (로컬 미러 · 오프라인).

cmake_minimum_required(VERSION 3.28)

function(_axiontela_dep_platform_id out)
    if(WIN32)
        set(os windows)
    elseif(APPLE)
        set(os macos)
    else()
        set(os linux)
    endif()
    set(proc "${CMAKE_SYSTEM_PROCESSOR}")
    if(APPLE AND CMAKE_OSX_ARCHITECTURES)
        set(proc "${CMAKE_OSX_ARCHITECTURES}")
    endif()
    string(TOLOWER "${proc}" proc)
    if(proc MATCHES "^(amd64|x86_64|x64)$")
        set(arch x64)
    elseif(proc MATCHES "^(arm64|aarch64)$")
        set(arch arm64)
    else()
        set(arch "${proc}")
    endif()
    if(MSVC AND NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        set(compiler msvc)
    elseif(CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang")
        set(compiler appleclang)
    else()
        string(TOLOWER "${CMAKE_CXX_COMPILER_ID}" compiler)
    endif()
    set(${out} "${os}-${arch}-${compiler}" PARENT_SCOPE)
endfunction()

function(_axiontela_dep_cache_dir out)
    if(AXIONTELA_CACHE_DIR)
        set(dir "${AXIONTELA_CACHE_DIR}")
    elseif(DEFINED ENV{AXIONTELA_CACHE_DIR})
        set(dir "$ENV{AXIONTELA_CACHE_DIR}")
    elseif(WIN32 AND DEFINED ENV{LOCALAPPDATA})
        set(dir "$ENV{LOCALAPPDATA}/axiontela/cache")
    elseif(DEFINED ENV{XDG_CACHE_HOME})
        set(dir "$ENV{XDG_CACHE_HOME}/axiontela")
    else()
        set(dir "$ENV{HOME}/.cache/axiontela")
    endif()
    file(TO_CMAKE_PATH "${dir}" dir)
    set(${out} "${dir}" PARENT_SCOPE)
endfunction()

# 잠금 파일에서 version · url · sha256 을 읽는다
function(_axiontela_dep_read_lock lockfile platform out_version out_url out_sha)
    file(READ "${lockfile}" json)
    string(JSON format ERROR_VARIABLE err GET "${json}" format)
    if(err OR NOT format EQUAL 1)
        message(FATAL_ERROR "Axiontela: unsupported lock file format in ${lockfile}")
    endif()
    string(JSON version GET "${json}" sdks Axiontela version)
    string(JSON url ERROR_VARIABLE err GET "${json}" sdks Axiontela packages ${platform} url)
    if(err)
        set(url "")
    endif()
    string(JSON sha ERROR_VARIABLE err GET "${json}" sdks Axiontela packages ${platform} sha256)
    if(err)
        set(sha "")
    endif()
    set(${out_version} "${version}" PARENT_SCOPE)
    set(${out_url} "${url}" PARENT_SCOPE)
    set(${out_sha} "${sha}" PARENT_SCOPE)
endfunction()

function(axiontela_dependency)
    cmake_parse_arguments(ARG "" "MODE;LOCKFILE;SOURCE_DIR" "COMPONENTS" ${ARGN})
    if(NOT ARG_MODE)
        set(ARG_MODE PACKAGE)
    endif()
    string(TOUPPER "${ARG_MODE}" ARG_MODE)
    if(TARGET Axiontela::Base)
        return() # 이미 연결됨 (같은 프로세스에 두 벌이 섞이지 않게 한 번만)
    endif()

    if(ARG_MODE STREQUAL "SOURCE")
        if(NOT ARG_SOURCE_DIR OR NOT EXISTS "${ARG_SOURCE_DIR}/CMakeLists.txt")
            message(FATAL_ERROR "Axiontela SOURCE mode: SOURCE_DIR '${ARG_SOURCE_DIR}' is not a Axiontela checkout")
        endif()
        set(AXIONTELA_BUILD_TESTS OFF CACHE BOOL "" FORCE)
        set(AXIONTELA_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
        add_subdirectory("${ARG_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/_deps/axiontela-build")
        message(STATUS "Axiontela: SOURCE mode (${ARG_SOURCE_DIR})")
        return()
    endif()

    set(version "")
    if(ARG_LOCKFILE AND EXISTS "${ARG_LOCKFILE}")
        _axiontela_dep_platform_id(platform)
        _axiontela_dep_read_lock("${ARG_LOCKFILE}" "${platform}" version url sha)
    elseif(ARG_MODE STREQUAL "PACKAGE")
        message(FATAL_ERROR "Axiontela PACKAGE mode needs LOCKFILE (pinned version + checksum)")
    endif()

    if(ARG_MODE STREQUAL "PACKAGE")
        if(NOT url OR NOT sha)
            message(FATAL_ERROR "Axiontela: ${ARG_LOCKFILE} has no package for platform '${platform}'")
        endif()
        _axiontela_dep_cache_dir(cache)
        set(dir "${cache}/Axiontela/${version}/${platform}")
        get_filename_component(archive_name "${url}" NAME)
        set(archive "${dir}/${archive_name}")
        set(root "${dir}/Axiontela-${version}-${platform}")
        set(stamp "${dir}/.verified-${sha}")

        if(NOT EXISTS "${stamp}")
            file(MAKE_DIRECTORY "${dir}")
            if(NOT EXISTS "${archive}")
                message(STATUS "Axiontela: downloading ${url}")
                file(DOWNLOAD "${url}" "${archive}.part" EXPECTED_HASH SHA256=${sha} STATUS st TLS_VERIFY ON)
                list(GET st 0 code)
                if(NOT code EQUAL 0)
                    file(REMOVE "${archive}.part")
                    message(FATAL_ERROR "Axiontela: download failed: ${st}")
                endif()
                file(RENAME "${archive}.part" "${archive}")
            endif()
            file(SHA256 "${archive}" actual)
            if(NOT actual STREQUAL sha)
                file(REMOVE "${archive}")
                message(FATAL_ERROR "Axiontela: checksum mismatch for ${archive} (expected ${sha}, got ${actual})")
            endif()
            file(REMOVE_RECURSE "${root}")
            file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${dir}")
            if(NOT EXISTS "${root}/lib/cmake/Axiontela/AxiontelaConfig.cmake")
                message(FATAL_ERROR "Axiontela: ${archive} is not a Axiontela package for ${platform}")
            endif()
            file(TOUCH "${stamp}")
        endif()
        set(Axiontela_DIR "${root}/lib/cmake/Axiontela" CACHE PATH "Axiontela package (PACKAGE mode)" FORCE)
    endif()

    if(version AND ARG_MODE STREQUAL "PACKAGE")
        find_package(Axiontela ${version} EXACT CONFIG REQUIRED COMPONENTS ${ARG_COMPONENTS})
    elseif(version)
        find_package(Axiontela ${version} CONFIG REQUIRED COMPONENTS ${ARG_COMPONENTS})
    else()
        find_package(Axiontela CONFIG REQUIRED COMPONENTS ${ARG_COMPONENTS})
    endif()
    message(STATUS "Axiontela: ${ARG_MODE} mode, version ${Axiontela_VERSION} (${Axiontela_DIR})")
endfunction()
