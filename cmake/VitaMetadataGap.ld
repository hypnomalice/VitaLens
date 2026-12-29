/* SPDX-License-Identifier: MIT */
/* Vita-elf-create appends SCE metadata to the executable segment. Keep an
 * 8 KiB address gap before writable data so large binaries never collide
 * with the 64 KiB segment boundary. */
SECTIONS
{
    . = ALIGN(0x1000);
    . += 0x2000;
}
INSERT AFTER .eh_frame;
