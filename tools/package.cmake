# 바이너리 패키지 만들기 — cmake -DPRESET=windows-msvc -P tools/package.cmake
#   build/<PRESET> 의 Debug · Release 를 한 접두사에 설치하고 (디버그 접미사 d), 매니페스트 · SBOM · SHA-256 과 함께 묶는다.
#   결과: out/packages/Semantoryta-<ver>-<platform>.{zip|tar.gz} (+ .sha256), 심볼은 -symbols 패키지로 따로.
cmake_minimum_required(VERSION 3.28)
if(NOT PRESET)
    message(FATAL_ERROR "usage: cmake -DPRESET=<configure preset> -P tools/package.cmake")
endif()
get_filename_component(_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(_build "${_root}/build/${PRESET}")
file(STRINGS "${_build}/CMakeFiles/semantoryta-package-info.txt" _info)
foreach(_line IN LISTS _info)
    if(_line MATCHES "^([A-Z_]+)=(.*)$")
        set(_PKG_${CMAKE_MATCH_1} "${CMAKE_MATCH_2}")
    endif()
endforeach()
set(_name "Semantoryta-${_PKG_VERSION}-${_PKG_PLATFORM}")
set(_stage "${_root}/out/packages/stage/${_name}")
set(_symstage "${_root}/out/packages/stage/${_name}-symbols")
file(REMOVE_RECURSE "${_stage}" "${_symstage}")
foreach(_cfg Debug Release)
    foreach(_comp Development Runtime Tools BackendLua BackendSandboxScript BackendNova)
        execute_process(COMMAND "${CMAKE_COMMAND}" --install "${_build}" --config ${_cfg} --prefix "${_stage}"
            --component ${_comp} RESULT_VARIABLE _rc OUTPUT_QUIET)
        if(NOT _rc EQUAL 0)
            message(FATAL_ERROR "install ${_cfg}/${_comp} failed")
        endif()
    endforeach()
    execute_process(COMMAND "${CMAKE_COMMAND}" --install "${_build}" --config ${_cfg} --prefix "${_symstage}"
        --component Symbols OUTPUT_QUIET)
endforeach()

# 매니페스트 (의존성 · ABI) 와 간단한 SBOM (SPDX 2.3 JSON) — 실제로 들어 있는 구성 요소만
file(READ "${_root}/axiontela.lock.json" _lock)
string(JSON _ax_ver GET "${_lock}" sdks Axiontela version)
string(REPLACE ";" "\", \"" _backends_json "${_PKG_BACKENDS}")
string(TIMESTAMP _now "%Y-%m-%dT%H:%M:%SZ" UTC)
file(WRITE "${_stage}/semantoryta-manifest.json" "{
  \"name\": \"Semantoryta\",
  \"version\": \"${_PKG_VERSION}\",
  \"platform\": \"${_PKG_PLATFORM}\",
  \"abiTag\": \"${_PKG_ABI_TAG}\",
  \"cAbiVersion\": ${_PKG_C_ABI},
  \"pluginAbiVersion\": ${_PKG_PLUGIN_ABI},
  \"gitCommit\": \"${_PKG_GIT_COMMIT}\",
  \"compiler\": \"${_PKG_COMPILER}\",
  \"backends\": [\"${_backends_json}\"],
  \"dependencies\": { \"Axiontela\": \"${_ax_ver}\" },
  \"configurations\": [\"Debug\", \"Release\"]
}
")
set(_pkgs "    { \"SPDXID\": \"SPDXRef-Semantoryta\", \"name\": \"Semantoryta\", \"versionInfo\": \"${_PKG_VERSION}\", \"downloadLocation\": \"https://github.com/blackvrice/Semantoryta\", \"licenseConcluded\": \"NOASSERTION\" },
    { \"SPDXID\": \"SPDXRef-Axiontela\", \"name\": \"Axiontela\", \"versionInfo\": \"${_ax_ver}\", \"downloadLocation\": \"https://github.com/blackvrice/Axiontela\", \"licenseConcluded\": \"NOASSERTION\" }")
if("Lua" IN_LIST _PKG_BACKENDS)
    string(APPEND _pkgs ",
    { \"SPDXID\": \"SPDXRef-Lua\", \"name\": \"Lua\", \"versionInfo\": \"5.4.7\", \"downloadLocation\": \"https://www.lua.org/ftp/lua-5.4.7.tar.gz\", \"licenseConcluded\": \"MIT\" }")
endif()
if("SandboxScript" IN_LIST _PKG_BACKENDS)
    string(APPEND _pkgs ",
    { \"SPDXID\": \"SPDXRef-SandboxScript\", \"name\": \"Sandbox script (vendored)\", \"versionInfo\": \"a7f99b9be4ab5816587d49e983256f91af732fc5\", \"downloadLocation\": \"https://github.com/blackvrice/Sandbox\", \"licenseConcluded\": \"NOASSERTION\" }")
endif()
file(WRITE "${_stage}/sbom.spdx.json" "{
  \"spdxVersion\": \"SPDX-2.3\",
  \"dataLicense\": \"CC0-1.0\",
  \"SPDXID\": \"SPDXRef-DOCUMENT\",
  \"name\": \"${_name}\",
  \"documentNamespace\": \"https://github.com/blackvrice/Semantoryta/sbom/${_name}\",
  \"creationInfo\": { \"created\": \"${_now}\", \"creators\": [\"Tool: semantoryta-package.cmake\"] },
  \"packages\": [
${_pkgs}
  ]
}
")

if(WIN32)
    set(_ext zip)
    set(_fmt zip)
else()
    set(_ext tar.gz)
    set(_fmt gnutar)
endif()
foreach(_pair "${_name};${_stage}" "${_name}-symbols;${_symstage}")
    list(GET _pair 0 _n)
    list(GET _pair 1 _dir)
    if(NOT EXISTS "${_dir}")
        continue()
    endif()
    set(_archive "${_root}/out/packages/${_n}.${_ext}")
    file(REMOVE "${_archive}")
    if(_fmt STREQUAL "gnutar")
        execute_process(COMMAND "${CMAKE_COMMAND}" -E tar czf "${_archive}" "${_n}" WORKING_DIRECTORY "${_dir}/..")
    else()
        execute_process(COMMAND "${CMAKE_COMMAND}" -E tar cf "${_archive}" --format=zip "${_n}" WORKING_DIRECTORY "${_dir}/..")
    endif()
    file(SHA256 "${_archive}" _sha)
    file(WRITE "${_archive}.sha256" "${_sha}  ${_n}.${_ext}\n")
    file(SIZE "${_archive}" _size)
    message(STATUS "${_n}.${_ext}: ${_size} bytes, sha256 ${_sha}")
endforeach()
