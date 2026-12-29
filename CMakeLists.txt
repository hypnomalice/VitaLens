# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.16)

option(VITALENS_HOST_BUILD   "Build native host library instead of PS Vita target" OFF)
option(VITALENS_BUILD_PLUGIN "Build optional vitalens.suprx TaiHEN universal GXM inspector plugin" ON)
option(VITALENS_BUILD_TESTS  "Build host unit tests when building natively" OFF)

if(DEFINED ENV{VITASDK} AND NOT DEFINED CMAKE_TOOLCHAIN_FILE AND NOT VITALENS_HOST_BUILD AND NOT VITALENS_BUILD_TESTS)
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "VitaSDK toolchain file")
endif()

project(VitaLens VERSION 1.0.0 LANGUAGES C)

set(VITALENS_SOURCES
    src/vlens_core.c
    src/vlens_mem.c
    src/vlens_sampler.c
    src/vlens_pgo.c
    src/vlens_shader_miss.c
)

add_library(VitaLens STATIC ${VITALENS_SOURCES})
add_library(VitaLens::VitaLens ALIAS VitaLens)

set_target_properties(VitaLens PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS ON
)

target_include_directories(VitaLens
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

target_compile_options(VitaLens PRIVATE
    -Wall -Wextra -Wno-unused-parameter
    -ffunction-sections -fdata-sections
)

if(VITA)
    target_compile_options(VitaLens PRIVATE -mcpu=cortex-a9 -mfpu=neon)
    target_link_libraries(VitaLens PUBLIC
        SceLibKernel_stub
        SceKernelThreadMgr_stub
        SceSysmem_stub
        SceIofilemgr_stub
        m
    )
    set(VITALENS_PC_LIBS "-lSceLibKernel_stub -lSceKernelThreadMgr_stub -lSceSysmem_stub -lSceIofilemgr_stub -lm")
    if(VITALENS_BUILD_PLUGIN)
        add_subdirectory(plugin)
    endif()
else()
    target_compile_definitions(VitaLens PUBLIC VITALENS_HOST_ONLY=1)
    find_package(Threads REQUIRED)
    target_link_libraries(VitaLens PUBLIC Threads::Threads m)
    set(VITALENS_PC_LIBS "-lpthread -lm")
    if(VITALENS_BUILD_TESTS)
        enable_testing()
        add_executable(test_vitalens_host tests/test_vitalens_host.c)
        target_link_libraries(test_vitalens_host PRIVATE VitaLens)
        add_test(NAME vitalens_host COMMAND test_vitalens_host)
    endif()
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

install(TARGETS VitaLens
    EXPORT VitaLensTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/vitalens DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT VitaLensTargets
    FILE VitaLensTargets.cmake
    NAMESPACE VitaLens::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/VitaLens
)
configure_package_config_file(
    cmake/VitaLensConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/VitaLensConfig.cmake"
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/VitaLens
)
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/VitaLensConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/VitaLensConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/VitaLensConfigVersion.cmake"
    cmake/VitaHardening.cmake
    cmake/VitaLensPGO.cmake
    cmake/VitaMetadataGap.ld
    cmake/VitaProfileInfo.ld
    tools/vitalens_host.py
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/VitaLens
)
configure_file(
    cmake/vitalens.pc.in
    "${CMAKE_CURRENT_BINARY_DIR}/vitalens.pc"
    @ONLY
)
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/vitalens.pc"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig
)
