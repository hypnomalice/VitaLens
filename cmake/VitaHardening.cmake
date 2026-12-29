# SPDX-License-Identifier: MIT
# VitaHardening.cmake — reusable PS Vita build hardening & viability checks.
#
# Usage:
#   find_package(VitaLens REQUIRED)
#   include(VitaHardening)
#   vitalens_harden_target(my_app_elf
#       ADD_METADATA_GAP ON
#       ENFORCE_CORTEX_A9 ON
#       CHECK_ELF_LIMITS ON
#       MAX_PT_LOAD_MIB 46
#   )

include_guard(GLOBAL)

set(_VITALENS_CMAKE_DIR "${CMAKE_CURRENT_LIST_DIR}")

function(vitalens_harden_target TARGET_NAME)
    cmake_parse_arguments(VL
        ""
        "ADD_METADATA_GAP;ENFORCE_CORTEX_A9;CHECK_ELF_LIMITS;MAX_PT_LOAD_MIB;PYTHON_EXE"
        ""
        ${ARGN}
    )

    if(NOT TARGET "${TARGET_NAME}")
        message(FATAL_ERROR "vitalens_harden_target: target '${TARGET_NAME}' does not exist")
    endif()

    if(NOT DEFINED VL_ADD_METADATA_GAP)
        set(VL_ADD_METADATA_GAP ON)
    endif()
    if(NOT DEFINED VL_ENFORCE_CORTEX_A9)
        set(VL_ENFORCE_CORTEX_A9 ON)
    endif()
    if(NOT DEFINED VL_CHECK_ELF_LIMITS)
        set(VL_CHECK_ELF_LIMITS ON)
    endif()
    if(NOT DEFINED VL_MAX_PT_LOAD_MIB)
        set(VL_MAX_PT_LOAD_MIB 46)
    endif()

    # 1. Enforce Cortex-A9 + NEON codegen on Vita builds unless already opted out
    if(VL_ENFORCE_CORTEX_A9 AND VITA)
        target_compile_options(${TARGET_NAME} PRIVATE
            $<$<COMPILE_LANGUAGE:C,CXX>:-mcpu=cortex-a9>
            $<$<COMPILE_LANGUAGE:C,CXX>:-mfpu=neon>
        )
    endif()

    # 2. Prevent vita-elf-create 64 KiB SCE metadata boundary failures
    if(VL_ADD_METADATA_GAP AND VITA)
        set(_gap_ld "${_VITALENS_CMAKE_DIR}/VitaMetadataGap.ld")
        if(EXISTS "${_gap_ld}")
            target_link_options(${TARGET_NAME} PRIVATE "-Wl,-T,${_gap_ld}")
            set_property(TARGET ${TARGET_NAME} APPEND PROPERTY LINK_DEPENDS "${_gap_ld}")
        endif()
    endif()

    # 3. Post-link PT_LOAD 48 MiB loader limit & alignment check (Vita 32-bit ELF)
    if(VL_CHECK_ELF_LIMITS AND VITA)
        set(_host_cli "")
        if(EXISTS "${_VITALENS_CMAKE_DIR}/../tools/vitalens_host.py")
            set(_host_cli "${_VITALENS_CMAKE_DIR}/../tools/vitalens_host.py")
        elseif(EXISTS "${_VITALENS_CMAKE_DIR}/vitalens_host.py")
            set(_host_cli "${_VITALENS_CMAKE_DIR}/vitalens_host.py")
        endif()
        if(NOT VL_PYTHON_EXE)
            find_package(Python3 QUIET COMPONENTS Interpreter)
            if(Python3_Interpreter_FOUND)
                set(VL_PYTHON_EXE "${Python3_EXECUTABLE}")
            else()
                set(VL_PYTHON_EXE "python3")
            endif()
        endif()
        if(_host_cli)
            add_custom_command(TARGET ${TARGET_NAME} POST_BUILD
                COMMAND "${VL_PYTHON_EXE}" "${_host_cli}" elf-check "$<TARGET_FILE:${TARGET_NAME}>"
                        --warn-mib "${VL_MAX_PT_LOAD_MIB}"
                COMMENT "[VitaLens] Checking PT_LOAD size (<48 MiB) & 64 KiB segment headroom for ${TARGET_NAME}"
                VERBATIM
            )
        endif()
    endif()
endfunction()
