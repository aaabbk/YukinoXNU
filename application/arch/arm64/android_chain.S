/* Android chain entry: called in place once the stock Image is decoded at
 * ANDROID_IMAGE_TARGET. Sanitises the EL1/EL2 state the kernel expects,
 * then jumps to a small self-contained stub (copied to ANDROID_CHAIN_STUB,
 * far above the copy window) that moves the Image to ANDROID_CHAIN_DST and
 * enters it with the live FDT, matching the arm64 boot protocol
 * (x0 = dtb, x1-x3 = 0). Never returns; the copy overwrites this code. */
.section .text.android_chain, "ax"
.global lk_android_chain_entry
.hidden lk_android_chain_entry
.type lk_android_chain_entry, %function
lk_android_chain_entry:
    /* x0 = live FDT, x1 = Image source, x2 = bytes, x3 = final entry,
     * x4 = where the caller placed the copy stub (0 keeps the historical
     * 0x4C000000 slot). */
    msr daifset, #0xf
    mov x16, x3
    mov x17, x1
    mov x18, x2
    mov x20, x0
    mov x21, x4
    /* The stock LK notifies ATF per CPU before the handover (0x29bc ->
     * 0x1bcd8: SMC 0x82000101 with x1 = cpu 0..6). Without it SPM keeps
     * supervising the AP in bootloader mode and hard-resets it moments
     * after the kernel starts. 0x16b34 returns 2 unconditionally, so the
     * stock path always takes this branch for every CPU including CPU0. */
    mov x19, xzr
1:  movz x0, #0x0101
    movk x0, #0x8200, lsl #16
    mov x1, x19
    smc #0
    add x19, x19, #1
    cmp x19, #7
    b.lt 1b
    /* The stock corot LK clears SCTLR_EL1 (SA0/C/I) before handing over.
     * LK runs at EL2, so SCTLR_EL1 still holds ABL residue; a stale D-cache
     * bit with the MMU off is UNPREDICTABLE before the kernel's first
     * printk. Clear M/C/I/SA0. */
    mrs x9, sctlr_el1
    movz x10, #0x1005
    movk x10, #0x4, lsl #16
    bic x9, x9, x10
    msr sctlr_el1, x9
    isb
    /* The stock LK disables the EL1 timers before the handover (0x1111c):
     * a pending ABL timer interrupt fires the moment the kernel unmasks
     * interrupts, long before its vector table or the GIC are ready. */
    msr cntp_ctl_el0, xzr
    msr cntp_cval_el0, xzr
    msr cntv_ctl_el0, xzr
    msr cntv_cval_el0, xzr
    isb
    dsb sy
    ic iallu
    dsb sy
    isb
    mov x0, x20
    mov x1, x17
    mov x2, x18
    mov x3, x16
    mov x9, x21
    cbnz x9, 9f
    movz x9, #0x0
    movk x9, #0x4c00, lsl #16
9:  br x9

/* Self-contained copy stub. Copied verbatim to ANDROID_CHAIN_STUB and run
 * with the MMU and caches off: it must not reference any LK code or data,
 * because the copy destination (0x40000000) overwrites the whole LK. Runs
 * as x0 = fdt, x1 = source, x2 = bytes (16-byte multiple), x3 = entry. */
.section .text.android_chain_stub, "ax"
.global lk_android_chain_stub
.hidden lk_android_chain_stub
.type lk_android_chain_stub, %function
lk_android_chain_stub:
    msr daifset, #0xf
    mov x10, x3          /* final entry */
    mov x6, x3           /* destination start */
    mov x5, x2           /* payload bytes */
    add x2, x2, #15
    and x2, x2, #-16
1:  ldp x8, x9, [x1], #16
    stp x8, x9, [x3], #16
    sub x2, x2, #16
    cbnz x2, 1b
    dsb sy
    /* The loader executed and wrote across the destination before this copy,
     * so the data cache can still hold its bytes as clean lines; a cached read
     * after the kernel enables its MMU would then serve them instead of the
     * Image just stored. Keep only what the destination range covers, discard
     * the lines, and never write back (the copy above went straight to
     * memory because the caches are off here). */
    mrs x11, ctr_el0
    ubfx x11, x11, #16, #4
    mov x12, #4
    lsl x12, x12, x11
    sub x13, x12, #1
    bic x14, x6, x13
    add x15, x6, x5
2:  dc ivac, x14
    add x14, x14, x12
    cmp x14, x15
    b.lo 2b
    dsb sy
    ic iallu
    dsb sy
    isb
    mov x1, xzr
    mov x2, xzr
    mov x3, xzr
    br x10
.global lk_android_chain_stub_end
.hidden lk_android_chain_stub_end
lk_android_chain_stub_end:
