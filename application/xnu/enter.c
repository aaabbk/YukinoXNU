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
    lk_puts("YukinoXNU: entering XNU\n");
    lk_xnu_jump(boot->entry, boot->args, boot->stack_top);
}
