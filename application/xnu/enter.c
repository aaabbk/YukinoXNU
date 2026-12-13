#include <lk/xnu.h>
#include <lk/boot.h>
#include <lk/log.h>
#include <lk/platform.h>
#include <lk/xnu_trace.h>
#include <lk/xnu_payload.h>
#include <lk/xnu_logdisk.h>
#include <lk/endian.h>

/* One byte into the kernel's stage slot (0x480b0000 + 30 * 0x1000).
 * The MMU and D-cache are off on this path, so the physical address is the one
 * the next boot reads back. The kernel overwrites the whole record as soon as
 * it publishes its first stage. */
static void stage_note(unsigned char byte)
{
    volatile lk_u32 *header = (volatile lk_u32 *)(lk_uptr)(0x480b0000UL + 30UL * 0x1000UL);
    header[1] = 0;
    header[2] = 1;
    ((volatile unsigned char *)header)[12] = byte;
    header[0] = 0x47545359U;
    __asm__ volatile("dsb sy" ::: "memory");
}

_Noreturn void lk_xnu_enter(void *context)
{
    const struct lk_xnu_boot *boot = context;
    /* 0xfd: the menu really called into the handoff. Without this the next menu
     * cannot tell "never entered" from "entered and refused". */
    stage_note(0xfd);
    /* Same fact in readable form. The binary record is what the menu decodes,
     * but it is invisible to every text reader (build/pull-bootlog.sh greps
     * YXNU: out of the ramoops window), so the handoff verdict would vanish
     * whenever the menu path is the broken one. */
    lk_platform_boot_note("xnu enter");
    /* Two ways to prove the other CPUs are not going to wake up under XNU:
     * a retired SMP session, or the PSCI confirmation taken during prepare.
     * The single-CPU profile only ever has the second one. */
    int cpus_off = lk_smp_quiesced() || lk_smp_off_confirmed();
    if (!boot || !boot->ready || boot->status || boot->unavailable || !cpus_off) {
        /* The watchdog is still armed here (the menu only disarms after a
         * presented frame), so this branch ends in a warm reset. Leave the
         * reason in the slot with its own byte instead of the reset looking
         * exactly like a kernel that died. */
        unsigned char why = !boot ? 1 :
            !boot->ready ? 2 :
            boot->status ? 3 :
            boot->unavailable ? 4 : 5;
        stage_note((unsigned char)(0xf0U | why));
        {
            /* A static table of string pointers would need R_AARCH64_ABS64
             * relocations, which check-image.py rejects: the loader must stay
             * position independent. Select the literal at the call site. */
            const char *reason = "xnu refused";
            switch (why) {
            case 1: reason = "xnu refused no boot"; break;
            case 2: reason = "xnu refused not ready"; break;
            case 3: reason = "xnu refused status"; break;
            case 4: reason = "xnu refused unavailable"; break;
            case 5: reason = "xnu refused cpus off"; break;
            default: break;
            }
            lk_platform_boot_note(reason);
        }
        lk_puts("YukinoXNU: XNU handoff refused\n");
        for (;;) __asm__ volatile("wfe");
    }
    /* The collection read armed a long window. Put the hung-kernel budget back
     * before anything else: XNU only reloads the counter (WDT_RESTART) and
     * never writes LENGTH, so this value decides how long a stopped kernel (or
     * a refused handoff spinning in wfe) takes to hand the record to the next
     * boot. */
    (void)lk_platform_watchdog_arm();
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
    /* 0xfe: the handoff passed every precondition and the jump is next. The
     * kernel overwrites the record as soon as it publishes its first stage, so
     * "fe" on the next menu means the kernel died before that. */
    stage_note(0xfe);
    lk_platform_boot_note("xnu jump");
    {
        /* Which payload this boot actually jumped into: 1 collection, 2
         * embedded, 3 initrd. The stage byte above says only "jumped", and
         * after a reset the difference decides whether the collection reader
         * is the thing to look at. Goes to the root partition's log, so the
         * record survives even when the ramoops ring is rewritten. */
        char text[24];
        lk_u32 at = 0;
        const char *tag = "kc: jump src=";
        for (lk_u32 i = 0; tag[i] && at + 2 < sizeof(text); ++i) text[at++] = tag[i];
        int src = lk_xnu_payload_source;
        text[at++] = (char)('0' + (src < 0 || src > 9 ? 0 : src));
        text[at] = 0;
        lk_logdisk_line(text);
    }
    lk_puts("YukinoXNU: entering XNU\n");
    lk_xnu_jump(boot->entry, boot->args, boot->stack_top);
}
