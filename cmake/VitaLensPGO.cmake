# SPDX-License-Identifier: MIT
# VitaLensPGO.cmake — turnkey dual-stage GCC PGO for any PS Vita port.
#
# Usage:
#   set(VITALENS_PGO "OFF" CACHE STRING "OFF, GENERATE, or USE")
#   include(VitaLensPGO)
#   vitalens_enable_pgo(
#       EXE_TARGET mygame_vita
#       TARGETS mygame_runtime mygame_vita
#       EXCLUDE_REGEX "(main_vita|vita_devmenu)\\.(c|cpp)$"
#   )

include_guard(GLOBAL)

set(_VITALENS_PGO_CMAKE_DIR "${CMAKE_CURRENT_LIST_DIR}")

function(vitalens_enable_pgo)
    cmake_parse_arguments(PGO
        ""
        "EXE_TARGET;MODE;PROFILE_DIR;EXCLUDE_REGEX"
        "TARGETS"
        ${ARGN}
    )

    if(NOT DEFINED PGO_MODE)
        if(DEFINED VITALENS_PGO)
            set(PGO_MODE "${VITALENS_PGO}")
        else()
            set(PGO_MODE "OFF")
        endif()
    endif()

    if(PGO_MODE STREQUAL "OFF" OR PGO_MODE STREQUAL "")
        return()
    endif()

    if(NOT CMAKE_C_COMPILER_ID STREQUAL "GNU")
        message(FATAL_ERROR "[VitaLens PGO] Requires GCC (VitaSDK arm-vita-eabi-gcc)")
    endif()

    if(NOT PGO_EXE_TARGET OR NOT TARGET "${PGO_EXE_TARGET}")
        message(FATAL_ERROR "[VitaLens PGO] EXE_TARGET must name a valid executable target")
    endif()

    if(NOT PGO_PROFILE_DIR)
        set(PGO_PROFILE_DIR "${CMAKE_BINARY_DIR}/vitalens-pgo-data")
    endif()

    if(PGO_MODE STREQUAL "GENERATE")
        set(_flags
            "-fprofile-generate=${PGO_PROFILE_DIR}"
            -fno-profile-values
            -fprofile-info-section
            -fprofile-update=atomic
        )
        target_compile_definitions(${PGO_EXE_TARGET} PRIVATE VITALENS_PGO_GENERATE=1)
        if(VITA)
            set(_pgo_ld "${_VITALENS_PGO_CMAKE_DIR}/VitaProfileInfo.ld")
            if(EXISTS "${_pgo_ld}")
                target_link_options(${PGO_EXE_TARGET} PRIVATE "-Wl,-T,${_pgo_ld}")
                set_property(TARGET ${PGO_EXE_TARGET} APPEND PROPERTY LINK_DEPENDS "${_pgo_ld}")
            endif()
        endif()
        message(STATUS "[VitaLens PGO] GENERATE enabled -> profile dir: ${PGO_PROFILE_DIR}")
    elseif(PGO_MODE STREQUAL "USE")
        file(GLOB_RECURSE _gcda_files "${PGO_PROFILE_DIR}/*.gcda")
        if(NOT _gcda_files)
            message(FATAL_ERROR
                "[VitaLens PGO] No .gcda files found in ${PGO_PROFILE_DIR}. "
                "Run: python3 vitalens_host.py pgo-finish ${PGO_PROFILE_DIR} <snapshot.gcov ...>")
        endif()
        set(_flags
            "-fprofile-use=${PGO_PROFILE_DIR}"
            -fno-profile-values
            -fprofile-correction
            -Wno-error=missing-profile
            -Wno-error=coverage-mismatch
        )
        message(STATUS "[VitaLens PGO] USE enabled -> loading .gcda from: ${PGO_PROFILE_DIR}")
    else()
        message(FATAL_ERROR "[VitaLens PGO] MODE must be OFF, GENERATE, or USE (got '${PGO_MODE}')")
    endif()

    set(_all_targets ${PGO_TARGETS})
    list(APPEND _all_targets ${PGO_EXE_TARGET})
    list(REMOVE_DUPLICATES _all_targets)

    foreach(_t IN LISTS _all_targets)
        if(TARGET "${_t}")
            target_compile_options(${_t} PRIVATE ${_flags})
            if(PGO_MODE STREQUAL "GENERATE")
                target_compile_definitions(${_t} PRIVATE VITALENS_PGO_GENERATE=1)
            elseif(PGO_MODE STREQUAL "USE" AND PGO_EXCLUDE_REGEX)
                get_target_property(_srcs ${_t} SOURCES)
                foreach(_s IN LISTS _srcs)
                    if(_s MATCHES "${PGO_EXCLUDE_REGEX}")
                        set_property(SOURCE "${_s}" TARGET_DIRECTORY ${_t} APPEND PROPERTY COMPILE_OPTIONS -fno-profile-use)
                    endif()
                endforeach()
            endif()
        endif()
    endforeach()

    target_link_options(${PGO_EXE_TARGET} PRIVATE ${_flags})
endfunction()
