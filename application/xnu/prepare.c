#include <lk/xnu.h>
#include <lk/xnu_abi.h>
#include <lk/xnu_payload.h>
#include <lk/adt.h>
#include <lk/memory.h>
#include <lk/xnu_trace.h>
#include <lk/log.h>
#ifdef LK_UNIXNU_D83
#include <lk/ios_identity_d83.h>
#else
#include <lk/ios_identity.h>
#endif

_Static_assert(sizeof(struct lk_xnu_boot_args) <= LK_XNU_ADT_OFFSET, "boot_args before ADT");
_Static_assert(LK_XNU_TRACE_OFFSET >= sizeof(struct lk_xnu_boot_args) &&
               LK_XNU_TRACE_OFFSET + LK_XNU_TRACE_SIZE <= LK_XNU_ADT_OFFSET, "private trace sidecar before ADT");
_Static_assert(LK_XNU_ADT_OFFSET + LK_ADT_MAX_SIZE <= LK_XNU_STACK_OFFSET, "ADT before handoff stack");
_Static_assert(LK_XNU_STACK_OFFSET + LK_XNU_PAGE_SIZE == LK_XNU_METADATA_SIZE, "reserved handoff stack");

static void blocked(struct lk_xnu_boot *boot, int status, const char *reason)
{
    boot->status = status; boot->unavailable = reason; boot->ready = 0;
}
static void put64(unsigned char *p, lk_u64 v)
{
    for (lk_u32 i = 0; i < 8; ++i) p[i] = (unsigned char)(v >> (i * 8));
}

static int platform_compatible(struct lk_adt_writer *w, const char *primary)
{
#ifdef LK_UNIXNU_D83
    /* OS identity first, followed by the board DTS compatible list. */
    static const char compatible[] = "D83AP\0realme,RE6022L1\0mediatek,mt6989";
    const lk_u32 cells = 2;
    (void)primary;
    return lk_adt_property(w, "compatible", compatible, sizeof(compatible)) ||
           lk_adt_property(w, "#address-cells", &cells, 4) ||
           lk_adt_property(w, "#size-cells", &cells, 4);
#else
    char names[128]; lk_u32 n = 0;
    const char generic[] = "yukino,arm64";
    if (!primary) return -1;
    while (primary[n] && n < sizeof(names) - sizeof(generic) - 1) {
        names[n] = primary[n]; ++n;
    }
    if (primary[n]) return -1;
    names[n++] = 0;
    memcpy(names + n, generic, sizeof(generic));
    return lk_adt_property(w, "compatible", names, n + sizeof(generic));
#endif
}

static int argument(const char *command,const char *wanted)
{
    lk_u64 length=0;while(wanted[length])++length;
    while(*command){
        while(*command==' ')++command;
        const char *word=command;while(*command && *command!=' ')++command;
        if((lk_u64)(command-word)==length){
            unsigned i=0;while(i<length && word[i]==wanted[i])++i;
            if(i==length)return 1;
        }
    }
    return 0;
}
static int ios_mode(const char *command){return argument(command,"yukino-ios-userland=1");}

#ifdef LK_UNIXNU_D83
#ifdef LK_XNU_CPU7
/* The X4 MIDR is shared by CPUs 4..7. Only MPIDR 0x700 is the prime core.
 * No second CPU_ON: use the worker verified during the initial SMP session. */
const char *lk_xnu_select_prime(const struct lk_smp_result *smp, void (*continuation)(void))
{
    if (lk_xnu_arch_affinity() == LK_XNU_PRIME_AFFINITY) return 0;
    if (!smp || smp->requested != 8 || smp->primary >= 8)
        return "XNU CPU7 fallback: no eight-core topology";
    const volatile struct lk_smp_cpu *cpu = &lk_smp_cpus[7];
    if (cpu->cpu_on) return "XNU CPU7 fallback: CPU_ON failed";
    if (smp->passed_mask != 0xff) return "XNU CPU7 fallback: SMP self-test incomplete";
    if (cpu->target != LK_XNU_PRIME_AFFINITY ||
        (cpu->mpidr & LK_MPIDR_AFFINITY_MASK) != LK_XNU_PRIME_AFFINITY)
        return "XNU CPU7 fallback: MPIDR mismatch";
    /* AFFINITY_INFO64 at level 0 must report ON, not ON_PENDING. */
    if (lk_psci_call(LK_PSCI_SMC, 0xc4000004U, cpu->target, 0, 0) != 0)
        return "XNU CPU7 fallback: PSCI did not confirm ON";
    struct lk_smp_result selected = *smp;
    selected.main = 7;
    /* One way: once the worker reclaims the stack, we cannot migrate back. */
    (void)lk_smp_handoff(&selected, continuation);
    return "XNU CPU7 fallback: handoff refused";
}
#endif

/* Emit just the executing PE, using the reference ADT's CPU node names. */
static int boot_cpu(struct lk_adt_writer *w, const struct lk_xnu_environment *env)
{
#ifdef LK_XNU_CPU7
    const int prime = env->boot_affinity == LK_XNU_PRIME_AFFINITY;
    const lk_u32 affinity = prime ? LK_XNU_PRIME_AFFINITY : 0;
    if (env->boot_affinity != lk_xnu_arch_affinity()) return -1;
#else
    const int prime = 0;
    const lk_u32 affinity = 0;
#endif
    const lk_u32 cluster = prime ? 'P' : 'E';
    if (env->boot_affinity != affinity || env->counter_frequency != 13000000U) return -1;
    return lk_adt_begin(w, "cpus") || lk_adt_begin(w, prime ? "cpu7" : "cpu0") ||
           lk_adt_string(w, "device_type", "cpu") ||
           lk_adt_string(w, "compatible", prime ? "arm,cortex-x4" : "arm,cortex-a720") ||
           lk_adt_property(w, "reg", &affinity, 4) ||
           lk_adt_property(w, "cluster-type", &cluster, 4) ||
           lk_adt_property(w, "timebase-frequency", &env->counter_frequency, 4) ||
           lk_adt_string(w, "state", "running") || lk_adt_end(w) || lk_adt_end(w) ||
           lk_adt_begin(w, "psci") || lk_adt_string(w, "compatible", "arm,psci-1.0") ||
           lk_adt_string(w, "method", "smc") || lk_adt_end(w);
}
#else
/* One /cpus child. XNU's generic ARM64 platform reads timebase-frequency from
 * the node whose state is "running", and ml_parse_cpu_topology() takes phys_id
 * from "reg", so all four properties are load bearing. */
static int cpu_entry(struct lk_adt_writer *w, const char *name, lk_u32 core, lk_u32 die,
                      lk_u64 affinity, lk_u64 midr, lk_u32 timebase, int running)
{
    unsigned char affinity_bytes[8], midr_bytes[8];
    put64(affinity_bytes, affinity); put64(midr_bytes, midr);
    int failed = lk_adt_begin(w, name) ||
                 lk_adt_string(w, "device_type", "cpu") ||
                 lk_adt_string(w, "compatible", "arm,armv8") ||
                 lk_adt_property(w, "reg", affinity_bytes, 8) ||
                 lk_adt_property(w, "midr", midr_bytes, 8) ||
                 lk_adt_property(w, "cluster-core-id", &core, 4) ||
                 lk_adt_property(w, "die-cluster-id", &die, 4) ||
                 lk_adt_property(w, "timebase-frequency", &timebase, 4) ||
                 lk_adt_string(w, "state", running ? "running" : "halted") ||
                 lk_adt_end(w);
    return failed ? -1 : 0;
}

#endif

/* IODTNVRAM::initImageFormat() reads the volatile CHRP bank out of /chosen
 * (nvram-bank-size, nvram-bank-count, nvram-current-bank, nvram-proxy-data)
 * and panics "IONVRAMCHRPHandler creation failed" when it is absent. This is
 * UniXNU's empty 8 KiB bank, byte for byte: an outer "nvram" header, the apple
 * header whose adler32 covers the generation field to the end of the bank,
 * then "common" (2048 bytes) and "free" partitions. IONVRAMCHRPHandler walks
 * the partitions by header len and only ever sees an empty variable region. */
static unsigned char nvram_proxy[8192];
static unsigned char *chrp_header(unsigned char *h, const char *name, lk_u32 bytes)
{
    memset(h, 0, 16);
    h[0] = 0x70;
    h[2] = (unsigned char)(bytes / 16);
    h[3] = (unsigned char)(bytes / 16 >> 8);
    for (unsigned i = 0; name[i] && i < 12; ++i) h[4 + i] = (unsigned char)name[i];
    lk_u32 sum = 0;
    for (unsigned i = 0; i < 16; ++i) sum += h[i];
    while (sum > 255) sum = (sum & 255) + (sum >> 8);
    h[1] = (unsigned char)sum;
    return h;
}
static lk_u32 adler32(const unsigned char *p, lk_u32 length)
{
    lk_u32 low = 1, high = 0;
    for (lk_u32 i = 0; i < length; ++i) {
        if (!(i % 5000)) { low %= 65521; high %= 65521; }
        low += p[i];
        high += low;
    }
    return ((high % 65521) << 16) | (low % 65521);
}
static int nvram_properties(struct lk_adt_writer *w)
{
    lk_u32 bank_size = sizeof(nvram_proxy), bank_count = 1, current_bank = 0;
    lk_u32 checksum;
    memset(nvram_proxy, 0, sizeof(nvram_proxy));
    chrp_header(nvram_proxy, "nvram", 32);
    chrp_header(nvram_proxy + 32, "common", 16 + 2048);
    chrp_header(nvram_proxy + 2096, "free", sizeof(nvram_proxy) - 2096);
    checksum = adler32(nvram_proxy + 20, sizeof(nvram_proxy) - 20);
    nvram_proxy[16] = (unsigned char)checksum;
    nvram_proxy[17] = (unsigned char)(checksum >> 8);
    nvram_proxy[18] = (unsigned char)(checksum >> 16);
    nvram_proxy[19] = (unsigned char)(checksum >> 24);
    return lk_adt_property(w, "nvram-bank-size", &bank_size, 4) ||
           lk_adt_property(w, "nvram-bank-count", &bank_count, 4) ||
           lk_adt_property(w, "nvram-current-bank", &current_bank, 4) ||
           lk_adt_property(w, "nvram-proxy-data", nvram_proxy, sizeof(nvram_proxy));
}

static int tree(struct lk_xnu_boot *boot, const struct lk_xnu_image *image,
                  const struct lk_xnu_profile *profile, const struct lk_xnu_environment *env,
                  lk_u64 dram_base, const char *command, const struct lk_memory_map *map)
{
    struct lk_adt_writer w;
    int ios=ios_mode(command);
    int development=ios && argument(command,"yukino-desktop=1");
#ifdef LK_UNIXNU_D83
    /* The UniXNU command line has no legacy yukino-ios-userland switch.
     * Select identity independently of desktop, storage and display policy. */
    const int ios_identity = 1;
    if (!profile->single_cpu || profile->psci_method != LK_PSCI_SMC ||
        profile->sparse_memory || env->root_partition) return -1;
#else
    const int ios_identity = ios;
#endif
    lk_u32 method=profile->psci_method ? (lk_u32)profile->psci_method:LK_PSCI_SMC;
    lk_u32 security_domain=1, platform_code_only=1;
    lk_u32 production=0, security=1;
    lk_u32 kernel_ctrr=0;
    if (lk_adt_init(&w, (void *)(lk_uptr)boot->adt, LK_ADT_MAX_SIZE) ||
        lk_adt_begin(&w, "device-tree") || lk_adt_string(&w, "model", ios_identity ? lk_ios_product:profile->model) ||
        platform_compatible(&w, ios_identity ? lk_ios_board:profile->compatible) ||
        (ios_identity && lk_adt_string(&w,"target-type",lk_ios_target)) ||
        (development && lk_adt_string(&w,"serial-number",lk_ios_development_serial)) ||
        lk_adt_begin(&w, "chosen") || lk_adt_string(&w, "boot-args", command) ||
        lk_adt_string(&w, "firmware-version", "YukinoXNU") ||
        lk_adt_property(&w, "dram-base", &dram_base, sizeof(dram_base)) ||
        lk_adt_property(&w, "dram-size", &env->actual_ram, sizeof(env->actual_ram)) ||
        lk_adt_property(&w, "psci-method", &method, sizeof(method)) ||
        (env->random_seed && lk_adt_property(&w, "random-seed", env->random_seed,
                                             LK_XNU_RANDOM_SEED_SIZE)) ||
        /* Facts the iOS 27 kexts read out of /chosen. fuxi's booting
         * os-profiles ios-27.0.1-24A446-v57ap profile.toml supplies all of
         * them: AppleImage4's constructor fails on a missing node and AMFI
         * panics without these policy values; the kernel itself reads
         * kernel-ctrr-to-be-enabled in ml_unsafe_kernel_text_init(). */
        lk_adt_property(&w,"kernel-ctrr-to-be-enabled",&kernel_ctrr,4) ||
        lk_adt_string(&w,"crypto-hash-method","sha2-384") ||
        lk_adt_property(&w,"boot-manifest-hash",lk_ios_boot_manifest,sizeof(lk_ios_boot_manifest)) ||
        lk_adt_string(&w,"osenvironment","main") ||
        lk_adt_property(&w,"security-domain",&security_domain,4) ||
        lk_adt_property(&w,"amfi-only-platform-code",&platform_code_only,4) ||
        lk_adt_property(&w,"certificate-production-status",&production,4) ||
        lk_adt_property(&w,"effective-production-status-ap",&production,4) ||
        lk_adt_property(&w,"certificate-security-mode",&security,4) ||
        lk_adt_property(&w,"effective-security-mode-sep",&security,4) ||
#ifdef LK_UNIXNU_D83
        lk_adt_property(&w, "board-id", &lk_ios_board_id, 4) ||
        lk_adt_string(&w, "root-matching", lk_ios_root_matching) ||
#endif
        lk_adt_property(&w,"chip-id",&lk_ios_chip_id,4) ||
        lk_adt_property(&w,"unique-chip-id",&lk_ios_development_id,8) ||
        nvram_properties(&w)) return -1;
    if(ios){
        lk_u32 scale=3;
        if(lk_adt_string(&w,"system-firmware-version","YukinoXNU") ||
           lk_adt_string(&w,"yukino-hardware-platform",profile->compatible) ||
           lk_adt_property(&w,"display-scale",&scale,sizeof(scale)))return -1;
    }
    /* Explicit local development desktop profile, matching ios-sweet's
     * native development-device path. No authenticated production identity. */
    if(development){
        /* MobileGestalt uses these identity inputs when hashing a local app
         * installation ID. Without them it waits for absent Apple radios.
         * No network service, hardware capability or real MAC is published. */
        if(lk_adt_property(&w,"mac-address-wifi0",lk_ios_development_wifi,6) ||
           lk_adt_property(&w,"mac-address-bluetooth0",lk_ios_development_bluetooth,6))return -1;
    }
    if(lk_adt_begin(&w,"memory-map"))return -1;
    for (lk_u32 i = 0; i < image->count; ++i) {
        char key[24] = "Kernel-";
        lk_u32 j = 0;
        while (j < 16 && image->segments[i].name[j]) { key[7 + j] = image->segments[i].name[j]; ++j; }
        key[7 + j] = 0;
        if (!j || lk_adt_u64_pair(&w, key, boot->physical_base +
                (image->segments[i].address - image->virtual_base), image->segments[i].size)) return -1;
    }
    if (lk_adt_u64_pair(&w, "BootArgs", boot->args, sizeof(struct lk_xnu_boot_args)) ||
        lk_adt_u64_pair(&w, "DeviceTree", boot->adt, 0) ||
        (boot->ramdisk_size && lk_adt_u64_pair(&w, "RAMDisk", boot->ramdisk, boot->ramdisk_size)) ||
        (boot->trustcache_size && lk_adt_u64_pair(&w, "TrustCache",
            boot->trustcache, boot->trustcache_size)) ||
        /* UniXNU's generator always emits this child, and AppleImage4's
         * constructor panics when fromPath("/chosen/manifest-properties")
         * returns NULL. It boots with an empty node. */
        lk_adt_end(&w) || lk_adt_begin(&w,"manifest-properties") || lk_adt_end(&w) ||
        lk_adt_end(&w) || lk_adt_begin(&w, "memory") ||
        lk_adt_string(&w, "device_type", "memory") ||
        lk_adt_u64_pair(&w, "reg", boot->physical_base, boot->memory_size) || lk_adt_end(&w)) return -1;
    /* XNU's generic ARM64 defaults are counts of Apple's 24 MHz clock.
     * This existing ADT interface takes picoseconds; XNU converts them to the
     * actual timebase. Keep 250/125 ms lock deadlines and a 10 us spin window.
     * Do not disable deadlock detection or extend deadlines for emulation. */
    const lk_u64 lock_ps=250000000000ULL,ticket_ps=125000000000ULL;
    const lk_u64 spin_ps=10000000ULL,panic_ps=524288000000ULL;
    if(lk_adt_begin(&w,"machine-timeouts") ||
       lk_adt_property(&w,"lock",&lock_ps,8) ||
       lk_adt_property(&w,"ticket-lock",&ticket_ps,8) ||
       lk_adt_property(&w,"mutex-spin",&spin_ps,8) ||
       lk_adt_property(&w,"lock-panic",&panic_ps,8) || lk_adt_end(&w))return -1;
    /* CPU suspend/resume and peripheral wake restoration are not implemented
     * by the native platform. Advertise that limitation to root-domain policy
     * before it attempts to quiesce CPUs after display idle. Display blanking
     * and ordinary per-CPU idle remain independent of system suspend. */
    lk_u32 sleep_disabled=1, vmm_present=1;
#ifdef LK_UNIXNU_D83
    const lk_u32 max_vnodes = 78848; /* resolved 24B156 adt.defaults */
#else
    const lk_u32 max_vnodes = 66560;
#endif
    if(lk_adt_begin(&w,"defaults") ||
       lk_adt_property(&w,"sleep-disabled",&sleep_disabled,4) ||
       /* Keep the selected OS profile's platform defaults. */
       lk_adt_property(&w,"vmm-present",&vmm_present,4) ||
       lk_adt_property(&w,"kern.maxvnodes",&max_vnodes,4))return -1;
    if(ios){
        lk_u32 no_effaceable=1;
        if(lk_adt_property(&w,"no-effaceable-storage",&no_effaceable,4))return -1;
    }
    if(lk_adt_end(&w))return -1;
    /* The iOS 27 kext set reads all three nodes unconditionally: AppleImage4's
     * constructor fromPath()s /options and /product and panics when either is
     * missing (v139 died on /product). UniXNU always emits the nodes, empty
     * when unconfigured; fuxi boots its 24A446 userspace with them. */
    lk_u32 home=2,opposed=1;
    if(lk_adt_begin(&w,"options") || lk_adt_end(&w) ||
       lk_adt_begin(&w,"buttons") || lk_adt_property(&w,"home-button-type",&home,4) ||
       lk_adt_property(&w,"opposed-power-vol-buttons",&opposed,4) || lk_adt_end(&w) ||
       lk_adt_begin(&w,"product"))return -1;
    for(unsigned i=0;i<sizeof(lk_ios_product_ui)/sizeof(lk_ios_product_ui[0]);++i)
        if(lk_adt_property(&w,lk_ios_product_ui[i].name,lk_ios_product_ui[i].data,
                           lk_ios_product_ui[i].size))return -1;
    if(lk_adt_end(&w))return -1;
    if(profile->sparse_memory){
        static unsigned char extents[LK_MEMORY_MAX_USABLE*16];
        lk_u32 count=0;
        lk_u64 limit=boot->physical_base+boot->memory_size;
        for(lk_u32 i=0;i<map->usable_count;++i){
            lk_u64 begin=map->usable[i].base,end=begin+map->usable[i].size;
            if(begin<boot->physical_base)begin=boot->physical_base;
            if(end>limit)end=limit;
            begin=(begin+LK_XNU_PAGE_SIZE-1)&~(LK_XNU_PAGE_SIZE-1);
            end&=~(LK_XNU_PAGE_SIZE-1);
            if(begin>=end)continue;
            put64(extents+count*16,begin);put64(extents+count*16+8,end-begin);++count;
        }
        if(!count || lk_adt_begin(&w,"yukino-memory") ||
           lk_adt_property(&w,"usable-ranges",extents,count*16) || lk_adt_end(&w))return -1;
    }
#ifdef LK_UNIXNU_D83
    if (boot_cpu(&w, env)) return -1;
#else
    /* XNU's generic ARM64 platform requires /cpus even for a single core:
     * pe_identify_machine() takes timebase-frequency from the child whose
     * state is "running", and ml_parse_cpu_topology() walks /cpus to build the
     * topology. A single-CPU profile never opens an SMP session, so
     * smp->requested stays zero and this node used to be omitted entirely;
     * the kernel then iterated a table it had never initialised and died
     * before its own end-of-loop mark. Emit the boot CPU itself whenever SMP
     * published nothing, and never emit an empty container. */
    if (lk_adt_begin(&w, "cpus")) return -1;
    lk_u32 emitted = 0;
    if (env->smp && env->smp->requested && env->smp->requested <= LK_SMP_MAX_CPUS) {
        for (lk_u32 i = 0; i < env->smp->requested; ++i) {
            if (!(env->smp->passed_mask & (1U << i))) continue;
            if (profile->single_cpu && lk_smp_cpus[i].target != env->boot_affinity) continue;
            char name[6] = "cpu"; lk_u32 at = 3;
            if (i >= 10) name[at++] = '1';
            name[at++] = '0' + i % 10; name[at] = 0;
            if (cpu_entry(&w, name, i, 0, lk_smp_cpus[i].target, lk_smp_cpus[i].midr,
                          env->counter_frequency,
                          lk_smp_cpus[i].target == env->boot_affinity)) return -1;
            ++emitted;
        }
    }
    if (!emitted) {
        lk_u64 midr;
        __asm__ volatile("mrs %0, midr_el1" : "=r"(midr));
        if (cpu_entry(&w, "cpu0", 0, 0, env->boot_affinity, midr,
                      env->counter_frequency, 1)) return -1;
    }
    if (lk_adt_end(&w)) return -1;
#endif
    if (profile->resources) {
        struct lk_xnu_io io = {0};
        if (profile->resources(env->tree, &io))return -1;
        if(ios){io.framebuffer=env->framebuffer;io.display_dpi=env->display_dpi;}
        if(lk_xnu_write_io(&w,&io))return -1;
    }
    if (profile->describe && profile->describe(&w, env)) return -1;
    if (lk_adt_end(&w) || lk_adt_finish(&w, &boot->adt_size)) return -1;
    const void *value; lk_u32 size;
    if (lk_adt_lookup((const void *)(lk_uptr)boot->adt, boot->adt_size,
                     "/chosen/memory-map", "DeviceTree", &value, &size) || size != 16) return -1;
    put64((unsigned char *)(lk_uptr)value + 8, boot->adt_size);
    return 0;
}

void lk_xnu_prepare(struct lk_memory_map *map, struct lk_memory_range source,
                     const struct lk_xnu_environment *env, struct lk_xnu_boot *boot)
{
    if (!boot) return;
    memset(boot, 0, sizeof(*boot));
    blocked(boot, LK_XNU_NO_KERNEL, "XNU kernel payload missing");
    if (!source.size) return;
    if (!map || !source.base || source.size > ~(lk_u64)0 - source.base ||
        map->bank_count > LK_MEMORY_MAX_BANKS || map->reserved_count > LK_MEMORY_MAX_RESERVED) {
        blocked(boot, LK_XNU_INVALID, "XNU payload RAM bounds invalid"); return;
    }
    int ram = 0, reserved = 0;
    for (lk_u32 i = 0; i < map->bank_count; ++i)
        if (lk_memory_range_contains(&map->banks[i], &source)) ram = 1;
    for (lk_u32 i = 0; i < map->reserved_count; ++i)
        if (lk_memory_range_contains(&map->reserved[i], &source)) reserved = 1;
    if (!ram || !reserved) { blocked(boot, LK_XNU_INVALID, "XNU payload is not reserved RAM"); return; }
    struct lk_xnu_payload payload;
    int status = lk_xnu_payload_open((const void *)(lk_uptr)source.base, source.size, &payload);
    if (status) {
        blocked(boot, status, status == LK_XNU_UNSUPPORTED ? "XNU payload container unsupported; expected YUKXNU01 or Mach-O" :
                                                         "XNU payload container validation failed"); return;
    }
    /* Name the source and, when the collection was refused, the step that
     * refused it. The kernel prints its boot arguments, so this one token makes
     * "which payload ran" a fact in the persistent log instead of a screenshot
     * of the loader console. */
    {
        static char tagged[LK_XNU_COMMAND_LINE_SIZE];
        extern int lk_xnu_payload_source;
        extern int lk_xnu_collection_status;
        lk_u32 n = 0;
        const char *text = payload.command_line;
        while (*text && n < sizeof(tagged) - 1) tagged[n++] = *text++;
        const char *tag = " yukino-src=";
        while (*tag && n < sizeof(tagged) - 1) tagged[n++] = *tag++;
        const char *src = "unknown";
        switch (lk_xnu_payload_source) {
        case LK_XNU_SOURCE_COLLECTION: src = "collection"; break;
        case LK_XNU_SOURCE_EMBEDDED:   src = "embedded";   break;
        case LK_XNU_SOURCE_INITRD:     src = "initrd";     break;
        default: break;
        }
        while (*src && n < sizeof(tagged) - 1) tagged[n++] = *src++;
        if (lk_xnu_payload_source != LK_XNU_SOURCE_COLLECTION) {
            const char *fail = " yukino-kc-fail=";
            while (*fail && n < sizeof(tagged) - 1) tagged[n++] = *fail++;
            unsigned code = (unsigned)lk_xnu_collection_status;
            char digits[3]; unsigned d = 0;
            if (!code) code = 0;
            digits[d++] = (char)('0' + code / 10); digits[d++] = (char)('0' + code % 10);
            unsigned skip = 0;
            while (skip < d && digits[skip] == '0' && skip + 1 < d) ++skip;
            while (skip < d && n < sizeof(tagged) - 1) tagged[n++] = digits[skip++];
        }
        tagged[n] = 0;
        payload.command_line = tagged;
    }
    struct lk_xnu_image image;
    status = lk_xnu_inspect(payload.kernel, payload.kernel_size, &image);
    if (status) {
        blocked(boot, status, status == LK_XNU_UNSUPPORTED ? "XNU Mach-O requirements or relocations unsupported" :
                                                         "XNU Mach-O validation failed"); return;
    }
    struct lk_xnu_profile profile = {0};
    lk_platform_xnu_profile(&profile);
    if (profile.single_cpu) {
        /* Require an explicit payload; never silently override CPU options. */
        const char *p = payload.command_line;
        int one = 0;
        while (*p) {
            while (*p == ' ') ++p;
            const char *word = p;
            while (*p && *p != ' ') ++p;
            if (p - word >= 5 && word[0] == 'c' && word[1] == 'p' && word[2] == 'u' &&
                word[3] == 's' && word[4] == '=') {
                if (p - word != 6 || word[5] != '1' || one++) {
                    blocked(boot, LK_XNU_UNSUPPORTED, "XNU bring-up requires exactly cpus=1"); return;
                }
            }
        }
        if (!one) { blocked(boot, LK_XNU_UNSUPPORTED, "XNU bring-up requires cpus=1"); return; }
    }
    lk_u64 tail = LK_XNU_METADATA_SIZE + ((payload.ramdisk_size + LK_XNU_PAGE_SIZE - 1) & ~(LK_XNU_PAGE_SIZE - 1));
    if(!env){blocked(boot,LK_XNU_HANDOFF_MISSING,"XNU handoff environment missing");return;}
    if(!env->random_seed){blocked(boot,LK_XNU_HANDOFF_MISSING,"XNU hardware random seed unavailable");return;}
    lk_u64 dram_base=map->banks[0].base;
    for(lk_u32 i=1;i<map->bank_count;++i)if(map->banks[i].base<dram_base)dram_base=map->banks[i].base;
    /* The hardware inventory sizes memSizeActual, but it is not a licence to
     * refuse the handoff. When a platform cannot decode its DRAM controller,
     * the memory map is still the bootloader's own description of RAM: derive
     * the same bound from the highest described bank. A board that has neither
     * has no usable memory description at all, and that is the only case worth
     * refusing. */
    lk_u64 actual_ram = env->actual_ram;
    if (!actual_ram) {
        for (lk_u32 i = 0; i < map->bank_count; ++i) {
            lk_u64 end = map->banks[i].base + map->banks[i].size;
            if (end > dram_base && end - dram_base > actual_ram) actual_ram = end - dram_base;
        }
    }
    if(!actual_ram){blocked(boot,LK_XNU_HANDOFF_MISSING,"Hardware RAM size unavailable");return;}
    if(actual_ram>~(lk_u64)0-dram_base){blocked(boot,LK_XNU_INVALID,"Hardware RAM size overflow");return;}
    lk_u64 hardware_end=dram_base+actual_ram;
    lk_u64 base, window = 0;
    lk_u64 minimum_window = (image.size + tail + 16 * 1024 * 1024 + LK_XNU_BASE_ALIGN - 1) & ~(LK_XNU_BASE_ALIGN - 1);
    if (lk_memory_find(map, minimum_window, LK_XNU_BASE_ALIGN, LK_XNU_BASE_ALIGN, hardware_end, &base)) {
        blocked(boot, LK_XNU_NO_MEMORY, "No safe RAM range for XNU and boot data"); return;
    }
    /* Default profiles use one contiguous range. Sparse profiles describe
     * the larger aperture plus explicit usable extents; native pmap retires
     * its reserved holes. memSizeActual is always the hardware inventory. */
    for (lk_u32 i = 0; i < map->usable_count; ++i)
        if (lk_memory_range_contains(&map->usable[i], &(struct lk_memory_range){base, image.size + tail}))
            window = map->usable[i].base + map->usable[i].size - base;
    if(profile.sparse_memory){
        for(lk_u32 i=0;i<map->usable_count;++i){
            lk_u64 end=map->usable[i].base+map->usable[i].size;
            if(end>hardware_end)end=hardware_end;
            if(end>base && end-base>window)window=end-base;
        }
    }
    if(window>hardware_end-base)window=hardware_end-base;
    if (window > ~(lk_u64)0 - image.virtual_base) window = ~(lk_u64)0 - image.virtual_base;
    window &= ~(LK_XNU_BASE_ALIGN - 1);
    if (window < image.size + tail) { blocked(boot, LK_XNU_NO_MEMORY, "XNU virtual memory window overflow"); return; }
    status = lk_xnu_load_with_tail(payload.kernel, payload.kernel_size, map, base, tail, boot);
    if (status) { blocked(boot, status, "XNU memory claim or load refused"); return; }
    if (payload.trustcache_size) {
        /* XNU accepts the trust cache only below the lowest kernel segment
         * (it is the EXTRADATA range that arm_vm_init keeps out of the
         * physmap). The 32 MiB virtual-base alignment leaves a gap before
         * the collection header; put the bundle at its top. */
        lk_u64 gap = image.header_address - image.virtual_base;
        lk_u64 span = (payload.trustcache_size + LK_XNU_PAGE_SIZE - 1) &
            ~(LK_XNU_PAGE_SIZE - 1);
        if (!span || span > gap) {
            blocked(boot, LK_XNU_INVALID, "TrustCache does not fit below the kernel"); return;
        }
        boot->trustcache = base + gap - span;
        boot->trustcache_size = payload.trustcache_size;
        memcpy((void *)(lk_uptr)boot->trustcache, payload.trustcache,
               payload.trustcache_size);
        lk_puts("YukinoXNU: TrustCache ");
        lk_puthex(boot->trustcache);
        lk_puts(" bytes=");
        lk_putdec(boot->trustcache_size);
        lk_puts("\n");
    }
    /* Proof that the image is handoff-shaped: an MH_EXECUTE kernel links with
     * chained fixups and expects its loader to walk the rebase chains. Zero
     * here for a fixup-carrying kernel means the chains were not applied and
     * the first data-pointer call will fault. An MH_FILESET collection is the
     * exception: XNU rebases and signs it itself, so the count stays zero on
     * purpose and the image is not proof of anything until XNU has run. */
    lk_puts(boot->fileset ? "YukinoXNU: XNU fixups=deferred (fileset)\n"
                          : "YukinoXNU: XNU fixups=");
    if (!boot->fileset) {
        lk_putdec(boot->fixups);
        lk_puts("\n");
    }
    boot->memory_size = window;
    boot->args = base + image.size;
    boot->adt = boot->args + LK_XNU_ADT_OFFSET;
    boot->stack_top = boot->args + LK_XNU_METADATA_SIZE;
    boot->ramdisk_size = payload.ramdisk_size;
    if (payload.ramdisk_size) {
        boot->ramdisk = boot->stack_top;
        memcpy((void *)(lk_uptr)boot->ramdisk, payload.ramdisk, payload.ramdisk_size);
    }
    if (tree(boot, &image, &profile, env, dram_base, payload.command_line, map)) {
        blocked(boot, LK_XNU_INVALID, "XNU Apple device tree construction failed"); return;
    }
    struct lk_xnu_args_input args_input = {
        .virtual_base = boot->virtual_base, .physical_base = base, .memory_size = window,
        .actual_memory_size = actual_ram, .top_of_kernel_data = base + boot->allocation_size,
        .adt_base = boot->adt, .adt_size = boot->adt_size, .command_line = payload.command_line,
        /* XNU's native vc console consumes Boot_Video directly. */
        .framebuffer = env->framebuffer,
    };
    if (lk_xnu_build_args(&args_input, (void *)(lk_uptr)boot->args)) {
        blocked(boot, LK_XNU_INVALID, "XNU boot_args construction failed"); return;
    }
    /* Sparse RAM already maps scanout. Reuse only that exact existing WB
     * identity block; never replace a RAM TTE with display/Device attributes.
     * If code/MMIO overlap the aperture, retain physical-only diagnostics. */
    if (env->trace) {
        struct lk_xnu_trace_config trace = *env->trace;
        trace.physical_only=0;
        trace.framebuffer_ram=profile.sparse_memory;
        trace.aperture=(struct lk_memory_range){base,window};
        if (!profile.trace_io || profile.trace_io(env->tree, &trace.io)) {
            blocked(boot, LK_XNU_HANDOFF_MISSING, "XNU early trace resources refused"); return;
        }
        void *sidecar=(void *)(lk_uptr)(boot->args+LK_XNU_TRACE_OFFSET);
        int trace_status=lk_xnu_trace_build(sidecar,&trace,map,
            (struct lk_memory_range){base,profile.sparse_memory ? boot->allocation_size:window},boot->stack_top);
        if(trace_status && profile.sparse_memory){
            trace.physical_only=1;trace.framebuffer_ram=0;
            trace_status=lk_xnu_trace_build(sidecar,&trace,map,
                (struct lk_memory_range){base,boot->allocation_size},boot->stack_top);
        }
        if(trace_status){blocked(boot,LK_XNU_HANDOFF_MISSING,"XNU early trace resources refused");return;}
    }
    if (profile.unavailable) { blocked(boot, LK_XNU_HANDOFF_MISSING, profile.unavailable); return; }
    if (!env->counter_frequency || !env->random_seed) {
        blocked(boot, LK_XNU_HANDOFF_MISSING, "XNU hardware timebase or random seed unavailable"); return;
    }
    if (env->boot_affinity != lk_xnu_arch_affinity() || lk_xnu_arch_check()) {
        blocked(boot, LK_XNU_UNSUPPORTED, "XNU ARM64 entry state or 16KiB granule unsupported"); return;
    }
    if (lk_smp_quiesce(env->smp)) {
#ifdef LK_XNU_CPU7
        /* A transferred boot must retire the complete SMP session, including
         * its original owner. Do not fall back to a partial FDT scan. */
        if (env->boot_affinity == LK_XNU_PRIME_AFFINITY) {
            const char *reason = "XNU CPU7 refused: PSCI OFF not confirmed for CPU0-6";
            lk_puts(reason); lk_puts("\n");
            blocked(boot, LK_XNU_HANDOFF_MISSING, reason); return;
        }
#endif
        /* A single-CPU profile never opened an SMP session, so quiesce has
         * nothing to retire and refuses by construction. Ask the firmware
         * instead: every CPU in the device tree must answer AFFINITY_INFO
         * with "off". If one is still on, name it - the next boot must not
         * have to guess which core was the problem. */
        static char cpu_off_reason[80];
        lk_u64 offender = 0;
        if (lk_smp_confirm_off(env->tree, &offender)) {
            lk_u32 at = 0;
            const char *prefix = "XNU CPU not off: 0x";
            while (prefix[at]) { cpu_off_reason[at] = prefix[at]; ++at; }
            for (lk_u32 i = 0; i < 16; ++i) {
                lk_u32 digit = (lk_u32)(offender >> (60 - 4 * i)) & 15;
                cpu_off_reason[at++] = (char)(digit < 10 ? '0' + digit : 'a' + digit - 10);
            }
            cpu_off_reason[at] = 0;
            blocked(boot, LK_XNU_HANDOFF_MISSING, cpu_off_reason); return;
        }
    }
    boot->status = 0; boot->unavailable = 0; boot->ready = 1;
}
