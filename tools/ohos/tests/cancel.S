// SPDX-License-Identifier: GPL-3.0-or-later

.text
    .rept 8
    adr x0, .Lready
    mov x1, #0xc00
    svc #0x27
    .endr
    b .
.Lready:
    .ascii "OHOS-ARM64-READY-TO-CANCEL"
    .space 0xc00 - (. - .Lready), 0x20
