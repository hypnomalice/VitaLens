/* SPDX-License-Identifier: MIT */
/* Retain GCC -fprofile-info-section records under -Wl,--gc-sections. */
SECTIONS
{
    .gcov_info : ALIGN(4)
    {
        __gcov_info_start = .;
        KEEP(*(.gcov_info))
        __gcov_info_end = .;
    }
}
INSERT AFTER .rodata;
