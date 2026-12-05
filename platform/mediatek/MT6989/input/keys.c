#include <platform/keys.h>
#include <lk/cpu.h>
#include <lk/log.h>
#include <lk/probe.h>

/* MT6989 SPMI controller. The device tree puts "pmif" at 0x1cc04000 for 0x8ff
 * bytes; the quick software interface channel lives in the same offsets the
 * MT6985 helper uses (0x880 window, 0x8a4 start), which is why only the base
 * changes here.
 */
#define PMIF_BASE 0x1cc04000UL

static int pmif_read(void *context, lk_u32 offset, lk_u32 *value)
{
    (void)context;
    if ((offset & 3) || offset > 0x8fb) return -1;
    return lk_probe_read32((const volatile lk_u32 *)(lk_uptr)(PMIF_BASE + offset), value);
}

static int pmif_write(void *context, lk_u32 offset, lk_u32 value)
{
    (void)context;
    /* AP software channel only. No PMIC data, no reset, no clock control. */
    if (offset != 0x880 && offset != 0x8a4) return -1;
    if ((offset == 0x880 && (value & (1U << 29))) || (offset == 0x8a4 && value != 1)) return -1;
    return lk_probe_write32((volatile lk_u32 *)(lk_uptr)(PMIF_BASE + offset), value);
}

static lk_u64 ticks(void *context) { (void)context; return lk_cpu_ticks(); }

int mt6989_pmif_open(struct lk_pmif *bus)
{
    if (!bus) return -1;
    *bus = (struct lk_pmif){0};
    lk_u32 init = 0, issue = 0, frequency = lk_cpu_counter_frequency();
    bus->stage = 10;
    if (frequency < 1000 || frequency > 1000000000 || pmif_read(0, 0, &init)) return -1;
    bus->stage = 11;
    bus->status = init;
    if (pmif_read(0, 0x3b8, &issue)) return -1;
    if (!(init & 1) || !(issue & 1)) { bus->stage = 12; bus->status = issue; return -1; }
    *bus = (struct lk_pmif){.read32 = pmif_read, .write32 = pmif_write, .ticks = ticks,
                            .timeout = frequency / 200, .channel = 0x880};
    return 0;
}

int mt6989_pmic_topstatus(struct lk_pmif *bus, unsigned char *status)
{
    if (!bus || !status) return -1;
    return lk_pmif_read8(bus, MT6989_PMIC_SLAVE, MT6989_TOPSTATUS, status);
}
