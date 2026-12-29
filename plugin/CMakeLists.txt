# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.16)

include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

add_executable(vitalens_plugin
    src/main.c
)

target_compile_options(vitalens_plugin PRIVATE
    -std=gnu11 -O2 -Wall -Wextra -Wno-unused-parameter
    -fno-builtin -mcpu=cortex-a9 -mfpu=neon
)

target_link_options(vitalens_plugin PRIVATE
    -Wl,-q -nostdlib
)

target_link_libraries(vitalens_plugin PRIVATE
    taihen_stub
    SceLibKernel_stub
    SceKernelThreadMgr_stub
    SceIofilemgr_stub
    SceAppMgr_stub
    SceDisplay_stub
    SceGxm_stub
    SceSysmem_stub
    gcc
)

vita_create_self(vitalens.suprx vitalens_plugin
    CONFIG "${CMAKE_CURRENT_SOURCE_DIR}/exports.yml"
    UNSAFE
)
