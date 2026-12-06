#include <lk/platform.h>
#include <lk/fdt.h>
#include <lk/log.h>
#include <lk/smccc.h>
#include <platform/watchdog.h>

/* Leaving the loader in a defined way. The AP watchdog is stopped early so the
 * boot menu can stay on screen; that makes an explicit reset necessary, and it
 * has to be a *warm* one or ramoops would lose the log that makes the round
 * trip worthwhile.
 *
 * The FDT is not handed to these hooks, so the watchdog block is addressed at
 * the address the resource matcher validates against mediatek,mt6989-wdt
 * (0x1c00b000, 0x100 bytes). The keyed SWRST write is the same one the MTK
 * kernel's restart handler uses.
 */
#define MT6989_WDT_BASE 0x1c00b000UL
#define MT6989_WDT_SIZE 0x100UL

_Noreturn void lk_platform_reboot(void)
{
    /* PSCI SYSTEM_RESET first. The watchdog write is a *watchdog* reset: the
     * bootloader records it as an abnormal termination in boot_para, and an
     * A/B device may then treat the slot as a failed boot, count it against
     * the retry budget and fall back to the other slot. PSCI tells the
     * firmware this is an ordinary reboot, which is what the menu's "Reboot"
     * and the two-key reset actually mean. The watchdog write stays as the
     * fallback for a PSCI implementation that refuses it. */
    struct lk_smc_result result;
    int called = lk_smccc_smc32(0x84000009U, 0, &result);
    /* A working SYSTEM_RESET never returns; reaching the next line means the
     * conduit refused the call or the firmware rejected the function. */
    lk_puts("YukinoXNU: psci reset returned call=");
    lk_putdec((unsigned)(called < 0 ? -called : called));
    lk_puts(" status=");
    lk_puthex(result.a[0]);
    lk_puts("\n");
    if (!mt6989_watchdog_reboot((volatile void *)(lk_uptr)MT6989_WDT_BASE,
                                MT6989_WDT_SIZE)) {
        lk_puts("YukinoXNU: watchdog reset requested\n");
    } else {
        lk_puts("YukinoXNU: watchdog reset unavailable\n");
    }
    /* The reset is asynchronous; wait for it rather than run on. */
    for (;;) __asm__ volatile("wfe");
}

_Noreturn void lk_platform_power_off(void)
{
    lk_puts("YukinoXNU: power off unavailable, halting\n");
    for (;;) __asm__ volatile("wfe");
}
