// SPDX-License-Identifier: GPL-3.0-or-later

.section .text.start,"ax",%progbits
.global _start
_start:
    b entry
    .word mod_header
    .ascii "HOMEBREW"
    .ascii "NRO0"
    .word 0, image_size, 0
    .word 0, text_size, ro_offset, ro_size, data_offset, data_size
    .word bss_size
    .org 0x80
entry:
    mov x0, x1
    bl tide_start
    svc #7
    b .

.section .rodata.mod,"a",%progbits
.balign 8
.global mod_header
mod_header:
    .ascii "MOD0"
    .word .Ldyn - mod_header, bss_begin_rel, bss_end_rel, 0, 0, 0
.balign 8
.Ldyn:
    .quad 0, 0
.incbin "libnx-LICENSE"
