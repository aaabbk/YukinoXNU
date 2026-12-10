#include <lk/xnu.h>
#include <lk/boot.h>
#include <lk/log.h>
#include <lk/xnu_trace.h>
#include <lk/endian.h>

_Noreturn void lk_xnu_enter(void *context)
{
    const struct lk_xnu_boot *boot = context;
    /* Two ways to prove the other CPUs are not going to wake up under XNU:
     * a retired SMP session, or the PSCI confirmation taken during prepare.
     * The single-CPU profile only ever has the second one. */
    int cpus_off = lk_smp_quiesced() || lk_smp_off_confirmed();
    if (!boot || !boot->ready || boot->status || boot->unavailable || !cpus_off) {
        lk_puts("YukinoXNU: XNU handoff refused\n");
        for (;;) __asm__ volatile("wfe");
    }
    lk_boot_status.stage = LK_STAGE_XNU;
    /* The retained screen capsule must not touch an unmapped pstore window. */
    if (lk_read_le64((const unsigned char *)(lk_uptr)boot->args + LK_XNU_TRACE_OFFSET) == LK_XNU_TRACE_MAGIC) {
        lk_puts("YukinoXNU: XNU entry="); lk_puthex(boot->entry);
        lk_puts(" args="); lk_puthex(boot->args);
        lk_puts(" RAM_window_MiB="); lk_putdec(boot->memory_size >> 20);
        /* 1 = mapped (tracing survives the MMU), 2 = physical only (it does
         * not). Printed before the jump because after it there may be no next
         * line at all. */
        /* The numbers XNU derives its bootstrap pagetable base from. Printed
         * before the jump because a bad physical_base shifts every mapping and
         * the only symptom is silence at the MMU transition. */
        /* Offsets are pinned by the static asserts in xnu_abi.h: virtual_base
         * 8, physical_base 16, top_of_kernel_data 32. */
        const unsigned char *args = (const unsigned char *)(lk_uptr)boot->args;
        lk_puts(" vb="); lk_puthex(lk_read_le64(args + 8));
        lk_puts(" base="); lk_puthex(lk_read_le64(args + 16));
        lk_puts(" top="); lk_puthex(lk_read_le64(args + 32));
        lk_puts(" trace=");
        lk_putdec((unsigned)lk_read_le64(
            (const unsigned char *)(lk_uptr)boot->args + LK_XNU_TRACE_OFFSET + 24));
        lk_puts("\n");
        (void)lk_log_persist_attach(0, 0);
    }
    /* The loader runs with the data cache off, so every store that built this
     * image went straight to DRAM. Any cache line the bootloader left behind at
     * the same physical addresses is now stale, and enabling the D-cache would
     * make that stale data visible again - over freshly written kernel code and
     * over the bootstrap page tables. Translation is off here, so the VA is the
     * PA and plain invalidation is enough.
     *
     * This is the same hazard application/compress/window.c already guards for
     * its decode window, and the only one that can turn a correct page table
     * into a hang at the first 'MSR SCTLR_EL1'. */
    {
        lk_u64 ctr;
        __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
        lk_u64 line = 4ULL << ((ctr >> 16) & 15);
        if (!line) line = 64;
        lk_u64 base = boot->physical_base;
        lk_u64 end = base + boot->allocation_size;
        for (lk_u64 at = base; at < end; at += line)
            __asm__ volatile("dc ivac, %0" :: "r"(at) : "memory");
        __asm__ volatile("dsb sy" ::: "memory");
        lk_puts("YukinoXNU: invalidated=");
        lk_putdec((end - base) >> 10); lk_puts(" KiB\n");
    }
    {
        /* Claim the kernel's stage slot before the jump with a single byte:
         * 0xfe means "the loader handed off, the kernel has written nothing
         * yet". The next menu can then tell three cases apart instead of one
         * ambiguous blank row - the loader never jumped, the loader jumped and
         * the kernel died before its first record, or the kernel's own marks.
         * The kernel overwrites this as soon as it records its first stage. */
        volatile lk_u32 *header = (volatile lk_u32 *)(lk_uptr)(0x480b0000UL + 30UL * 0x1000UL);
        header[1] = 0;
        header[2] = 1;
        ((volatile unsigned char *)header)[12] = 0xfe;
        header[0] = 0x47545359U;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    lk_puts("YukinoXNU: entering XNU\n");
    lk_xnu_jump(boot->entry, boot->args, boot->stack_top);
}
