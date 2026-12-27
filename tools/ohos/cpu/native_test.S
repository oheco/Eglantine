// SPDX-License-Identifier: GPL-3.0-or-later

.text
.Lentry:
    mrs x19, tpidr_el0
    mrs x20, tpidrro_el0
    cbz x20, .Lfail
    mov x21, #0x5aa5
    msr tpidr_el0, x21
    mrs x8, tpidr_el0
    cmp x8, x21
    b.ne .Lfail
    adr x22, .Lentry
    add x22, x22, #0x3000
    sub x22, x22, #0x84
    mov x23, #0x00ff00ff00ff00ff
    str x23, [x22]
    ldr x8, [x22]
    cmp x8, x23
    b.ne .Lfail
#ifdef GUEST_ALIGNMENT
    mov x11, #64
.Lalignment:
    ldar x8, [x22]
    cmp x8, x23
    b.ne .Lfail
    add x23, x23, #1
    stlr x23, [x22]
    subs x11, x11, #1
    b.ne .Lalignment
    ldr x8, [x22]
    cmp x8, x23
    b.ne .Lfail
#endif
    mrs x24, cntfrq_el0
    ldr x8, .Lfreq
    cmp x24, x8
    b.ne .Lfail
    mrs x25, cntpct_el0
    svc #0x1e
    mov x26, x0
    mov x0, #0x4b40
    movk x0, #0x4c, lsl #16
    svc #0xb
    svc #0x1e
    cmp x0, x26
    b.ls .Lfail
    mrs x8, cntpct_el0
    sub x8, x8, x25
    lsr x9, x24, #9
    cmp x8, x9
    b.lo .Lfail
    mrs x8, tpidr_el0
    cmp x8, x21
    b.ne .Lfail
    mrs x8, tpidrro_el0
    cmp x8, x20
    b.ne .Lfail
    msr tpidr_el0, x19
    add x22, x22, #0x14
    mov x8, #0
    mov x9, #0x800000
    str x8, [x22]
.Lloop:
    ldr x10, [x22]
    add x10, x10, #1
    str x10, [x22]
    add x8, x8, #1
    subs x9, x9, #1
    b.ne .Lloop
    ldar x10, [x22]
    cmp x10, x8
    b.ne .Lfail
    adr x0, .Lpass
    mov x1, #(.Lend - .Lpass)
    svc #0x27
    svc #0x7
    b .
.Lfail:
    adr x0, .Lerror
    mov x1, #(.Lpass - .Lerror)
    svc #0x27
    svc #0x7
    b .
.balign 8
.Lfreq:
    .quad GUEST_FREQ
.Lerror:
    .ascii "OHOS-CPU-FAIL"
.Lpass:
    .ascii "OHOS-CPU-PASS"
.Lend:
