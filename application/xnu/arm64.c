#include <lk/xnu.h>
#include <lk/log.h>

/* Whether this CPU can carry an arm64e kernel at all. The arm64e OS profile
 * needs FEAT_PAuth: ID_AA64ISAR1_EL1.APA/API, or the newer APA3/GPA3 pair in
 * ID_AA64ISAR2_EL1. The loader reads these at EL2, where they are readable
 * regardless of HCR_EL2, so the answer does not depend on our own trap setup.
 * Key-register writes are an EL1 property and cannot be judged from here. */
void lk_xnu_pac_report(void)
{
    lk_u64 isar1, isar2;
    __asm__ volatile("mrs %0, id_aa64isar1_el1" : "=r"(isar1));
    __asm__ volatile("mrs %0, id_aa64isar2_el1" : "=r"(isar2));
    lk_u64 legacy = ((isar1 >> 4) & 15) | ((isar1 >> 8) & 15);
    lk_u64 enhanced = (isar2 >> 12) & 15;
    lk_log_write("PAC isar1=");
    lk_log_hex(isar1);
    lk_log_write("\nPAC isar2=");
    lk_log_hex(isar2);
    lk_log_write("\nPAC arm64e=");
    lk_log_dec(legacy || enhanced ? 1 : 0);
    lk_log_write("\n");
}

lk_u64 lk_xnu_arch_affinity(void)
{
    lk_u64 value;
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(value));
    return value & LK_MPIDR_AFFINITY_MASK;
}

int lk_xnu_arch_check(void)
{
    lk_u64 level, control, features;
    __asm__ volatile("mrs %0, CurrentEL; mrs %1, id_aa64mmfr0_el1" : "=r"(level), "=r"(features));
    lk_u32 granule = (features >> 20) & 15;
    if (granule != 1 && granule != 2) return -1; /* 16KiB, optionally LPA2. */
    if (level == 4) __asm__ volatile("mrs %0, sctlr_el1" : "=r"(control));
    else if (level == 8) {
        lk_u64 hcr;
        __asm__ volatile("mrs %0, sctlr_el2; mrs %1, hcr_el2" : "=r"(control), "=r"(hcr));
        if (hcr & ((1ULL << 34) | (1ULL << 27) | 1)) return -1; /* VHE/TGE/stage 2. */
    } else return -1;
    return control & (5U | (1U << 25)) ? -1 : 0;
}
