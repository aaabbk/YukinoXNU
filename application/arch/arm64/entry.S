.section .text.boot, "ax"
.balign 8
.global _start
_start:
    b lk_entry
    .long 0
    .quad 0x80000
    .quad __image_end - _start
    .quad 8
    .quad 0, 0, 0
    .long 0x644d5241
    .long 0

lk_entry:
    /* Preserve x0-x3 exactly as the existing bootloader supplied them. */
    mrs x4, CurrentEL
    lsr x4, x4, #2
    cmp x4, #1
    b.eq 1f
    cmp x4, #2
    b.ne lk_rejected
    mrs x5, sctlr_el2
    b 2f
1:
    mrs x5, sctlr_el1
2:
    /* MTK LK clears only SCTLR.M before the handoff and can leave the
     * D-cache bit set. With the MMU off data accesses are Device-nGnRnE,
     * so accept that state and clear C instead of rejecting the entry. */
    tbnz x5, #0, lk_rejected
    bic x5, x5, #4
    cmp x4, #2
    b.eq 20f
    msr sctlr_el1, x5
    b 21f
20:
    msr sctlr_el2, x5
21:
    isb
    msr daifset, #0xf
    msr spsel, #1
    adr x9, __stack_top
    mov sp, x9

    /* Prove entry before anything else can fault: publish a valid pstore
     * record. x0-x5 carry the handoff (FDT, EL, SCTLR), so preserve them. */
    stp x0, x1, [sp, #-16]!
    stp x2, x3, [sp, #-16]!
    stp x4, x5, [sp, #-16]!
    mov x0, x4
    mov x1, x5
    bl lk_platform_boot_marker
    ldp x4, x5, [sp], #16
    ldp x2, x3, [sp], #16
    ldp x0, x1, [sp], #16

    adr x9, __bss_start
    adr x10, __bss_end
3:
    cmp x9, x10
    b.hs 4f
    str xzr, [x9], #8
    b 3b
4:
    adr x9, lk_vectors
    cmp x4, #2
    b.eq 5f
    msr vbar_el1, x9
    b 6f
5:
    msr vbar_el2, x9
6:
    isb
    bl lk_main

.global lk_rejected
lk_rejected:
    /* No RAM writes or attempted MMU teardown for an unsupported entry. */
    wfe
    b lk_rejected

.balign 2048
.global lk_vectors
.hidden lk_vectors
lk_vectors:
.rept 16
    b lk_exception_entry
    .balign 128
.endr

lk_exception_entry:
    msr daifset, #0xf
    /* Preserve only registers used by this fixup dispatcher. The probe
     * fault sites have exact PC/EC matches; unrelated faults still halt.
     */
    stp x0, x1, [sp, #-64]!
    stp x2, x3, [sp, #16]
    stp x9, x10, [sp, #32]
    stp x11, x12, [sp, #48]
    mrs x9, CurrentEL
    cmp x9, #8
    b.eq 7f
    mrs x0, esr_el1
    mrs x1, elr_el1
    mrs x2, far_el1
    b 8f
7:
    mrs x0, esr_el2
    mrs x1, elr_el2
    mrs x2, far_el2
8:
    lsr x11, x0, #26
    adr x10, lk_probe_read32_fault
    cmp x1, x10
    b.ne 9f
    cmp x11, #0x25 /* Data abort at the current EL, including alignment. */
    b.ne 11f
    adr x10, lk_probe_read32_failed
    b 10f
9:
    adr x10, lk_probe_read16_fault
    cmp x1, x10
    b.ne 15f
    cmp x11, #0x25
    b.ne 11f
    adr x10, lk_probe_read16_failed
    b 10f
15:
    adr x10, lk_probe_write32_fault
    cmp x1, x10
    b.ne 16f
    cmp x11, #0x25
    b.ne 11f
    adr x10, lk_probe_write32_failed
    b 10f
16:
    adr x10, lk_probe_dsu110_fault
    cmp x1, x10
    b.ne 11f
    cbz x11, 12f /* Undefined implementation-defined MRS. */
    cmp x11, #0x18
    b.ne 11f
12:
    adr x10, lk_probe_dsu110_failed
10:
    cmp x9, #8
    b.eq 13f
    msr elr_el1, x10
    b 14f
13:
    msr elr_el2, x10
14:
    ldp x11, x12, [sp, #48]
    ldp x9, x10, [sp, #32]
    ldp x2, x3, [sp, #16]
    ldp x0, x1, [sp], #64
    eret
11:
    add sp, sp, #64
    b lk_exception

.section .note.GNU-stack, "", %progbits
