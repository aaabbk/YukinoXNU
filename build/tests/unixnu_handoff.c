/* Replay the real loader in anonymous host memory. No CPU, MMIO or disk entry. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <lk/adt.h>
#include <lk/device.h>
#include <lk/log.h>
#include <lk/xnu.h>
#include <lk/xnu_abi.h>
#include <lk/xnu_payload.h>

#if !defined(LK_UNIXNU_D83) || defined(LK_XNU_ROOT_PARTITION) || defined(NDEBUG)
#error "This fixture requires the read-only RE6022L1 UniXNU profile and assertions"
#endif

int lk_xnu_payload_source = LK_XNU_SOURCE_COLLECTION, lk_xnu_collection_status;
volatile struct lk_smp_cpu lk_smp_cpus[LK_SMP_MAX_CPUS];
static lk_u64 executing;
static int refuse_off;
lk_u64 lk_xnu_arch_affinity(void) { return executing; }
int lk_xnu_arch_check(void) { return 0; }
int lk_smp_quiesce(const struct lk_smp_result *s) { assert(s->passed_mask == 255); return refuse_off; }
int lk_smp_confirm_off(const struct lk_fdt *dt, lk_u64 *id) { (void)dt; (void)id; abort(); }
void lk_puts(const char *s) { (void)s; }
void lk_puthex(lk_u64 n) { (void)n; }
void lk_putdec(lk_u64 n) { (void)n; }

#ifdef LK_XNU_CPU7
static lk_u64 psci_state;
static unsigned handoffs;
lk_u64 lk_psci_call(lk_u64 conduit, lk_u64 fid, lk_u64 target, lk_u64 level, lk_u64 unused)
{
    assert(conduit == LK_PSCI_SMC && fid == 0xc4000004U && target == 0x700 && !level && !unused);
    return psci_state;
}
int lk_smp_handoff(const struct lk_smp_result *s, void (*continuation)(void))
{
    assert(s->main == 7 && s->primary == (executing >> 8) && s->primary != 7 && continuation == abort);
    ++handoffs;
    return -1; /* A real successful transfer cannot return. */
}
static void selection(struct lk_smp_result smp)
{
    executing = 0x700;
    smp.primary = smp.main = 7;
    assert(!lk_xnu_select_prime(&smp, abort) && !handoffs);
    executing = 0;
    smp.primary = smp.main = 0;
    lk_smp_cpus[7].mpidr = 0x80000700;
    smp.passed_mask = 0x7f;
    const char *reason = lk_xnu_select_prime(&smp, abort);
    assert(reason && strstr(reason, "self-test") && !handoffs);
    lk_smp_cpus[7].cpu_on = -1;
    reason = lk_xnu_select_prime(&smp, abort);
    assert(reason && strstr(reason, "CPU_ON") && !handoffs);
    smp.passed_mask = 0xff;
    lk_smp_cpus[7].cpu_on = 0;
    lk_smp_cpus[7].mpidr = 0x600; /* another X4 must not be selected */
    assert(lk_xnu_select_prime(&smp, abort) && !handoffs);
    lk_smp_cpus[7].mpidr = 0x80000700;
    for (psci_state = 1; psci_state <= 2; ++psci_state)
        assert(lk_xnu_select_prime(&smp, abort) && !handoffs);
    psci_state = (lk_u64)-1;
    assert(lk_xnu_select_prime(&smp, abort) && !handoffs);
    psci_state = 0;
    assert(lk_xnu_select_prime(&smp, abort) && handoffs == 1 && smp.main == smp.primary);
    executing = 0x300;
    smp.primary = smp.main = 3;
    assert(lk_xnu_select_prime(&smp, abort) && handoffs == 2 && smp.main == smp.primary);
}
#endif

static FILE *input(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    assert(f && !fseek(f, 0, SEEK_END));
    long length = ftell(f);
    assert(length > 0);
    *size = (size_t)length;
    rewind(f);
    return f;
}

static void shift(struct lk_memory_range *ranges, lk_u32 count, lk_u64 offset)
{
    for (lk_u32 i = 0; i < count; ++i) ranges[i].base += offset;
}

int main(int argc, char **argv)
{
    assert(argc == 4);
    size_t count;
    FILE *f = input(argv[1], &count);
    void *data = malloc(count);
    assert(data && fread(data, 1, count, f) == count);
    fclose(f);
    struct lk_fdt dt;
    assert(!lk_fdt_open(data, count, &dt));
    const lk_u64 dram = 0x40000000, size = 16ULL << 30;
    /* Model the low loader slot, scanout, Android AB_STAGE / AB_STUB
     * (android_boot.c) and captured initrd. No physical addresses are mapped. */
    lk_u64 start, end;
    assert(!lk_fdt_chosen_u64(&dt, "linux,initrd-start", &start));
    assert(!lk_fdt_chosen_u64(&dt, "linux,initrd-end", &end) && start < end);
    const struct lk_memory_range extra[] = {
        {dram, 0x4000000}, {0xfd72f000, 0x28d0000}, {0x42400000, 0x2400000},
        {0x44800000, 256}, {start, end - start}
    };
    struct lk_memory_map map;
    assert(!lk_device_memory_discover(&dt, extra, sizeof(extra) / sizeof(extra[0]), &map));
    assert(map.bank_count == 1 && map.banks[0].base == dram && map.banks[0].size == size);
    f = input(argv[2], &count);
    assert(count < LK_XNU_MAX_IMAGE);
    lk_u64 source, claim = (count + 0xffff) & ~0xffffULL;
    assert(!lk_memory_find(&map, claim, 0x10000, 0x60000000, 0xc0000000, &source));
    assert(!lk_memory_claim(&map, (struct lk_memory_range){source, claim}));

    /* Reserve address space only. Even a stray write to a reserved hole
     * faults: just the source and the actual image allocation become writable. */
    size_t span = size + LK_XNU_BASE_ALIGN;
    void *arena = mmap(NULL, span, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    assert(arena != MAP_FAILED);
    lk_u64 mask = LK_XNU_BASE_ALIGN - 1;
    lk_u64 offset = (((lk_uptr)arena + mask) & ~mask) - dram;
    void *bytes = (void *)(lk_uptr)(source + offset);
    assert(!mprotect(bytes, claim, PROT_READ | PROT_WRITE));
    assert(fread(bytes, 1, count, f) == count);
    fclose(f);
    assert(!mprotect(bytes, claim, PROT_READ));
    struct lk_xnu_payload payload;
    struct lk_xnu_image image;
    assert(!lk_xnu_payload_open(bytes, count, &payload));
    assert(!lk_xnu_inspect(payload.kernel, payload.kernel_size, &image) && image.fileset);
    assert(!payload.ramdisk_size);
    const char *trust_path = getenv("UNIXNU_TRUST_CACHE");
    if (trust_path) {
        size_t length;
        f = input(trust_path, &length);
        assert(length == payload.trustcache_size && length <= LK_XNU_MAX_TRUSTCACHE);
        unsigned char *expected = malloc(length);
        assert(expected && fread(expected, 1, length, f) == length && !fclose(f));
        assert(!memcmp(expected, payload.trustcache, length));
        free(expected);
        const lk_uptr end_args = (lk_uptr)payload.command_line + strlen(payload.command_line) + 1;
        assert((lk_uptr)payload.trustcache == ((end_args + 15) & ~(lk_uptr)15));
        assert((lk_uptr)payload.trustcache + length == (lk_uptr)bytes + count);
    } else {
        assert(!payload.trustcache_size);
    }
    const lk_u64 allocation = image.size + LK_XNU_METADATA_SIZE;
    lk_u64 kernel;
    assert(!lk_memory_find(&map, (allocation + (16ULL << 20) + mask) & ~mask,
                           LK_XNU_BASE_ALIGN, LK_XNU_BASE_ALIGN, dram + size, &kernel));
    assert(!mprotect((void *)(lk_uptr)(kernel + offset), allocation, PROT_READ | PROT_WRITE));
    struct lk_memory_map physical = map;
    shift(map.banks, map.bank_count, offset);
    shift(map.reserved, map.reserved_count, offset);
    shift(map.usable, map.usable_count, offset);

    const unsigned char seed[LK_XNU_RANDOM_SEED_SIZE] = {1}; /* fixture only */
    const struct lk_smp_result smp = {.requested = 8, .passed_mask = 255};
    for (unsigned i = 0; i < 8; ++i) lk_smp_cpus[i].target = i << 8;
    const struct lk_framebuffer fb = {.base = extra[1].base, .size = extra[1].size,
        .width = 1264, .height = 2780, .stride = 1264 * 4, .format = LK_PIXEL_ARGB8888};
    struct lk_xnu_environment env = {.tree = &dt, .actual_ram = size, .counter_frequency = 13000000,
        .random_seed = seed, .smp = &smp, .framebuffer = &fb, .display_dpi = 560};
    struct lk_xnu_boot boot;
    const struct lk_memory_map initial = map;
#ifdef LK_XNU_CPU7
    selection(smp);
    executing = env.boot_affinity = 0x700;
#endif
    lk_xnu_prepare(&map, (struct lk_memory_range){source + offset, count}, &env, &boot);
    if (!boot.ready) fprintf(stderr, "prepare: %d %s\n", boot.status, boot.unavailable);
    assert(boot.ready && boot.fileset && !boot.fixups && boot.physical_base == kernel + offset);
    const struct lk_xnu_boot_args *args = (void *)(lk_uptr)boot.args;
    assert(!lk_xnu_check_args(args) && args->actual_memory_size == size);
    assert(args->physical_base == boot.physical_base && args->memory_size == boot.memory_size);
    assert(args->device_tree_size == boot.adt_size && args->top_of_kernel_data == boot.stack_top);
    const struct lk_memory_range window = {kernel, boot.memory_size};
    int safe = 0;
    for (lk_u32 i = 0; i < physical.usable_count; ++i)
        safe |= lk_memory_range_contains(&physical.usable[i], &window);
    assert(safe && boot.memory_size >= allocation);
    const void *adt = (void *)(lk_uptr)boot.adt;
    assert(!lk_adt_validate(adt, boot.adt_size));
    const void *value;
    lk_u32 length;
    if (trust_path) {
        lk_u64 span = (payload.trustcache_size + LK_XNU_PAGE_SIZE - 1) & ~(LK_XNU_PAGE_SIZE - 1);
        assert(image.header_address - image.virtual_base >= span);
        assert(boot.trustcache == boot.physical_base + (image.header_address - image.virtual_base) - span);
        assert(boot.trustcache_size == payload.trustcache_size);
        assert(!memcmp((const void *)(lk_uptr)boot.trustcache, payload.trustcache, boot.trustcache_size));
        const lk_u64 pair[] = {boot.trustcache, boot.trustcache_size};
        assert(!lk_adt_lookup(adt, boot.adt_size, "/chosen/memory-map", "TrustCache", &value, &length));
        assert(length == sizeof(pair) && !memcmp(value, pair, length));
    } else {
        assert(lk_adt_lookup(adt, boot.adt_size, "/chosen/memory-map", "TrustCache", &value, &length) == -2);
    }
    assert(!lk_adt_lookup(adt, boot.adt_size, "/chosen", "boot-args", &value, &length));
    assert(length == strlen(args->command_line) + 1 && !memcmp(value, args->command_line, length));
    assert(!lk_adt_lookup(adt, boot.adt_size, "/chosen", "dram-base", &value, &length));
    lk_u64 mapped = dram + offset;
    assert(length == 8 && !memcmp(value, &mapped, 8));
    f = fopen(argv[3], "wb");
    assert(f && fwrite(adt, 1, boot.adt_size, f) == boot.adt_size && !fclose(f));
    printf("Host replay: source=%#llx, window=[%#llx,%#llx), reserved=%u, ADT=%u bytes\n",
           (unsigned long long)source, (unsigned long long)kernel,
           (unsigned long long)(kernel + boot.memory_size), physical.reserved_count, boot.adt_size);
#ifdef LK_XNU_CPU7
    /* Both affinities are legal individually. An ADT for the wrong executing
     * PE must fail, as must an unconfirmed retirement of the original PE. */
    map = initial;
    env.boot_affinity = 0;
    lk_xnu_prepare(&map, (struct lk_memory_range){source + offset, count}, &env, &boot);
    assert(!boot.ready && boot.status == LK_XNU_INVALID);
    map = initial;
    env.boot_affinity = 0x700;
    refuse_off = -1;
    lk_xnu_prepare(&map, (struct lk_memory_range){source + offset, count}, &env, &boot);
    assert(!boot.ready && boot.status == LK_XNU_HANDOFF_MISSING && strstr(boot.unavailable, "OFF"));
    map = initial;
    refuse_off = 0;
    executing = env.boot_affinity = 0;
    lk_xnu_prepare(&map, (struct lk_memory_range){source + offset, count}, &env, &boot);
    assert(boot.ready && !lk_adt_lookup(adt, boot.adt_size, "/cpus/cpu0", "reg", &value, &length));
    assert(length == 4 && !memcmp(value, "\0\0\0\0", 4));
    assert(lk_adt_lookup(adt, boot.adt_size, "/cpus/cpu7", "state", &value, &length) == -2);
#endif
    /* Exercise refusal, including the case where LK saw all eight CPUs. */
    for (int invalid = 0; invalid < 3; ++invalid) {
        map = initial;
        struct lk_xnu_environment bad = env;
        if (invalid == 0) bad.boot_affinity = 0x100;
        if (invalid == 1) bad.counter_frequency = 24000000;
        if (invalid == 2) bad.root_partition = "xnu";
        lk_xnu_prepare(&map, (struct lk_memory_range){source + offset, count}, &bad, &boot);
        assert(!boot.ready && boot.status == LK_XNU_INVALID);
    }
    assert(!munmap(arena, span));
    free(data);
    return 0;
}
