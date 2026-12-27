// SPDX-License-Identifier: GPL-3.0-or-later

.section .rodata.ohos_clock,"a",%progbits
.balign 4
.global ohos_clock_image
.hidden ohos_clock_image
.type ohos_clock_image, %object
ohos_clock_image:
    b .Lentry
    .word .Lmod - ohos_clock_image
    .ascii "HOMEBREW"
    .ascii "NRO0"
    .word 0, 0x3000, 0
    .word 0, 0x1000
    .word 0x1000, 0x1000
    .word 0x2000, 0x1000
    .word 0x4000
    .org 0x80
.Lentry:
    adr x9, .Loutput
    mrs x8, cntfrq_el0
    str x8, [x9]
    add x10, x9, #0x1000
    mov w11, #0xff0000ff
    mov w12, #1024
.Lred:
    stp w11, w11, [x10], #8
    subs w12, w12, #1
    b.ne .Lred
    mov w11, #0xff00ff00
    mov w12, #1024
.Lgreen:
    stp w11, w11, [x10], #8
    subs w12, w12, #1
    b.ne .Lgreen
    ldr x0, [x9]
    svc #7
    b .
    .org 0x1000
.Lmod:
    .ascii "MOD0"
    .word 0, 0x2000, 0x6000, 0, 0, 0
    .org 0x2000
.Loutput:
    .quad 0
    .org 0x3000
.size ohos_clock_image, . - ohos_clock_image
