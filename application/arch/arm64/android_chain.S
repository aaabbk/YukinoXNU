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
    /* No SMC here. The stock MT6989 LK hands the kernel over inside the copy
     * stub instead (see below): it tells ATF the entry and the dtb, and ATF
     * performs the jump. An earlier revision issued MT6985's per-CPU
     * 0x82000101 from this spot, a function id that does not occur anywhere in
     * this device's own LK payload, which is why the kernel was started only to
     * be taken back by the secure monitor a moment later.
     */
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
    mov x7, x0           /* live FDT, survives the copy below */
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
    /* Hand the machine to the kernel the way this device's own loader does:
     * SMC 0xC2000115 with the entry in x1, the dtb in x2, x3 = 0 and x4 = 1.
     * The stock sequence assembles exactly this call right after printing
     * "booting linux @ 0x%llx ... dtb @ 0x%llx", and ATF is what actually
     * enters the kernel (the call does not return). Without it the secure
     * monitor keeps supervising the AP and resets it moments after start. */
    mov x0, #0x0115
    movk x0, #0xc200, lsl #16
    mov x1, x10
    mov x2, x7
    mov x3, xzr
    mov x4, #1
    smc #0
    /* Only reached if the monitor returned without taking over: fall back to
     * the arm64 boot protocol so the failure is at least defined. */
    mov x0, x7
    mov x1, xzr
    mov x2, xzr
    mov x3, xzr
    br x10
.global lk_android_chain_stub_end
.hidden lk_android_chain_stub_end
lk_android_chain_stub_end:
