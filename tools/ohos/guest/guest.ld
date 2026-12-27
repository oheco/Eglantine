/* SPDX-License-Identifier: GPL-3.0-or-later */

ENTRY(_start)
SECTIONS
{
    . = 0;
    .text : { KEEP(*(.text.start)) *(.text .text.*) . = ALIGN(4096); }
    .rodata : { KEEP(*(.rodata.mod)) *(.rodata .rodata.*) . = ALIGN(4096); }
    .data : { *(.data .data.*) BYTE(0) . = ALIGN(4096); }
    .bss (NOLOAD) : { *(.bss .bss.* COMMON) . = ALIGN(4096); }
    /DISCARD/ : { *(.eh_frame* .note* .comment) }
    text_size = SIZEOF(.text);
    ro_offset = ADDR(.rodata);
    ro_size = SIZEOF(.rodata);
    data_offset = ADDR(.data);
    data_size = SIZEOF(.data);
    image_size = ADDR(.bss);
    bss_size = SIZEOF(.bss);
    bss_begin_rel = ADDR(.bss) - mod_header;
    bss_end_rel = bss_begin_rel + bss_size;
}
