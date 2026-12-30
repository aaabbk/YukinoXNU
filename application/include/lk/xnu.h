#pragma once
#include <lk/memory_map.h>
#include <lk/simplefb.h>
#include <lk/smp.h>
struct lk_fdt;
struct lk_adt_writer;
struct lk_xnu_trace_config;

/* Already linked ARM64 Mach-O: MH_EXECUTE/MH_PRELOAD and MH_FILESET kernel
 * collections. Compressed kernelcaches, arm64e capability mismatches and
 * unresolved relocations must be handled before this interface. A collection's
 * chained fixups are XNU's job (osfmk/arm/arm_init.c), never the loader's.
 * Constants describe our bounded loader, not MT6985 physical addresses. */
#define LK_XNU_MAX_SEGMENTS 32U
#define LK_XNU_MAX_IMAGE (512ULL * 1024 * 1024)
#define LK_XNU_PAGE_SIZE 16384ULL
#define LK_XNU_BASE_ALIGN (32ULL * 1024 * 1024)
/* /chosen/random-seed contract. xnu-12377's prng_random.c sets
 * SEED_SIZE = SHA512_DIGEST_LENGTH (64) and, on every non-x86 target, asks the
 * bootloader for 4 * SEED_SIZE = 256 bytes; PE_get_random_seed() panics when
 * the ADT property is shorter ("Expected 256 seed bytes from bootloader").
 * xnu-8796 used SHA256 (64 total), which is why older ports publish 64. */
#define LK_XNU_RANDOM_SEED_SIZE 256U
enum lk_xnu_status {
    LK_XNU_OK, LK_XNU_INVALID = -1, LK_XNU_UNSUPPORTED = -2,
    LK_XNU_NO_MEMORY = -3, LK_XNU_NO_KERNEL = -4, LK_XNU_HANDOFF_MISSING = -5,
};
struct lk_xnu_segment { lk_u64 address, size, file_offset, file_size; lk_u32 protection; char name[16]; };
struct lk_xnu_image {
    lk_u64 virtual_base, size, entry;
    /* VA of the Mach-O header (lowest loaded segment). LC_DYLD_CHAINED_FIXUPS
     * states every rebase target and segment offset relative to this address. */
    lk_u64 header_address;
    /* LC_DYLD_CHAINED_FIXUPS payload, a file range in the source image. */
    lk_u64 fixups_offset, fixups_size;
    lk_u32 count;
    /* MH_FILESET: the image is a kernel collection and fixups are deferred. */
    int fileset;
    struct lk_xnu_segment segments[LK_XNU_MAX_SEGMENTS];
};
struct lk_xnu_boot {
    int status;
    lk_u64 physical_base, size, entry;
    lk_u64 fixups; /* Rebased pointers written into the loaded image. */
    const char *unavailable;
    lk_u64 virtual_base, allocation_size, memory_size;
    lk_u64 args, adt, ramdisk, ramdisk_size, trustcache, trustcache_size, stack_top;
    int fileset; /* Kernel collection: XNU rebases and signs it itself. */
    lk_u32 adt_size;
    int ready;
};
struct lk_xnu_environment {
    lk_u64 actual_ram;
    lk_u64 boot_affinity;
    lk_u32 counter_frequency; /* CNTFRQ_EL0, never a guessed CPU clock. */
    const struct lk_fdt *tree;
    const char *root_partition; /* Device configuration, never a runtime name guess. */
    const unsigned char *random_seed; /* Exactly LK_XNU_RANDOM_SEED_SIZE bytes. */
    const struct lk_framebuffer *framebuffer;
    lk_u32 display_dpi;
    const struct lk_smp_result *smp;
    const struct lk_xnu_trace_config *trace;
};
struct lk_xnu_io {
    struct lk_memory_range soc, gicd, gicr, pl011;
    const struct lk_framebuffer *framebuffer;
    lk_u32 display_dpi;
};
struct lk_xnu_profile {
    const char *model, *compatible;
    /* NULL permits entry for this profile's capabilities, which may be an
     * explicit single-CPU bring-up. Mach-O acceptance alone is insufficient. */
    const char *unavailable;
    /* Resource validation does not authorize kernel entry or touch MMIO. */
    int (*resources)(const struct lk_fdt *, struct lk_xnu_io *);
    /* LK still confirms every other CPU OFF before a single-CPU handoff. */
    int single_cpu;
    int psci_method; /* LK_PSCI_SMC/HVC; transport is a platform property. */
    int sparse_memory; /* Export checked usable extents across reserved holes. */
    int (*describe)(struct lk_adt_writer *, const struct lk_xnu_environment *);
    int (*trace_io)(const struct lk_fdt *, struct lk_memory_range *);
};
int lk_xnu_write_io(struct lk_adt_writer *, const struct lk_xnu_io *);
void lk_platform_xnu_profile(struct lk_xnu_profile *profile);
/* No physical access; output is cleared on failure. Input must remain immutable
 * through copying. This is structural validation, not signature verification. */
int lk_xnu_inspect(const void *source, lk_u64 size, struct lk_xnu_image *image);
/* Revalidates source and claims destination before any write. Source must be
 * inside a reserved RAM bank, destination must be usable RAM. On error no RAM
 * or map is changed. Copies file-backed segments, zeroes BSS and image holes.
 * Destination is never released/reused while a menu can reference it. */
int lk_xnu_load(const void *source, lk_u64 source_size, struct lk_memory_map *map,
                 lk_u64 physical_base, struct lk_xnu_boot *boot);
int lk_xnu_load_with_tail(const void *source, lk_u64 source_size, struct lk_memory_map *map,
                           lk_u64 physical_base, lk_u64 tail_size, struct lk_xnu_boot *boot);
/* Walks every LC_DYLD_CHAINED_FIXUPS rebase chain in the loaded copy and
 * returns the number of pointers rewritten, or a negative LK_XNU_* status. An
 * MH_EXECUTE kernel expects its loader (iBoot, normally) to have done this. */
int lk_xnu_apply_fixups(const void *source, lk_u64 source_size,
                        const struct lk_xnu_image *image, lk_u64 physical_base);
/* Called once before the menu. A loaded image alone is NOT a ready handoff:
 * Apple ADT, boot_args and secondary-CPU ownership are mandatory too. */
void lk_xnu_prepare(struct lk_memory_map *map, struct lk_memory_range source,
                          const struct lk_xnu_environment *environment, struct lk_xnu_boot *boot);
int lk_xnu_arch_check(void);
lk_u64 lk_xnu_arch_affinity(void);
#ifdef LK_XNU_CPU7
#define LK_XNU_PRIME_AFFINITY 0x700U
/* Returns NULL if already there, or a reason to keep the entry CPU. */
const char *lk_xnu_select_prime(const struct lk_smp_result *, void (*continuation)(void));
#endif
/* Reports the pointer-authentication ID fields once the console is attached. */
void lk_xnu_pac_report(void);
/* Menu callback: no discovery, allocation, parsing or CPU_OFF here. */
_Noreturn void lk_xnu_enter(void *context) __attribute__((visibility("hidden")));
_Noreturn void lk_xnu_jump(lk_u64 entry, lk_u64 args, lk_u64 stack_top)
    __attribute__((visibility("hidden")));
