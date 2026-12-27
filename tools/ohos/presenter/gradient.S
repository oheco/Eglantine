// SPDX-License-Identifier: GPL-3.0-or-later

.section .rodata
.balign 4
.global eglantine_gray_steps
.hidden eglantine_gray_steps
.type eglantine_gray_steps, %object
eglantine_gray_steps:
    mul w2, w0, w3
    udiv w2, w2, w4
    str w2, [x1, x0, lsl #2]
    add w0, w0, #1
    cmp w0, w4
    b.ls eglantine_gray_steps
    b .
.size eglantine_gray_steps, . - eglantine_gray_steps
