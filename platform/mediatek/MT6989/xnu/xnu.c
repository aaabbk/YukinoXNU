/* MT6989 XNU platform publication. Nothing here probes hardware: every value
 * is either read back from the live FDT or inherited from the loader, and the
 * XNU side revalidates it before its first MMIO access.
 */
#include <platform/xnu.h>
#include <lk/fdt.h>
#ifdef LK_XNU_BOOTSTRAP
/* The first bring-up has no touch, charger or WiFi adapter for this board yet.
 * Keeping the hooks weak lets the ADT stay valid (no device nodes) while the
 * kernel, memory map and display are proven one stage at a time.
 */
__attribute__((weak)) int lk_device_xnu_touch(struct lk_adt_writer *w,const struct lk_xnu_environment *env)
{(void)w;(void)env;return 0;}
__attribute__((weak)) int lk_device_xnu_power(struct lk_adt_writer *w,const struct lk_xnu_environment *env)
{(void)w;(void)env;return 0;}
__attribute__((weak)) int lk_device_xnu_wifi(struct lk_adt_writer *w,const struct lk_xnu_environment *env)
{(void)w;(void)env;return 0;}
#include <lk/adt.h>
#include <lk/secure_rng.h>
#include <platform/display.h>
#include <platform/ufs.h>
#endif

int mt6989_xnu_resources(const struct lk_fdt *tree, struct lk_xnu_io *io)
{
    if (!io) return -1;
    *io = (struct lk_xnu_io){0};
    struct lk_memory_range reg[2]; lk_u32 count;
    /* dts/live.dts interrupt-controller@c400000: reg = <0 0xc400000 0 0x40000
     * 0 0xc440000 0 0x200000>, compatible "arm,gic-v3". MT6989 keeps the
     * MT6985 distributor/redistributor split, so only the window is published;
     * the kernel's GIC driver owns probe and configuration. */
    if (!tree || lk_fdt_root_resources(tree, "arm,gic-v3", 0x0c400000, reg, 2, &count) ||
        count != 2 || reg[0].size != 0x40000 ||
        reg[1].base != 0x0c440000 || reg[1].size != 0x200000) return -1;
    io->gicd = reg[0];
    io->gicr = reg[1];
#ifdef LK_UNIXNU_D83
    /* devicetree.py arm_io_window rounds the exported GIC span to 16 MiB. */
    io->soc = (struct lk_memory_range){0x0c000000, 0x1000000};
#else
    io->soc = (struct lk_memory_range){0x0c400000, 0x240000};
#endif
    return 0;
}

#ifdef LK_XNU_BOOTSTRAP
int mt6989_xnu_trace_io(const struct lk_fdt *tree, struct lk_memory_range *io)
{
    struct mt6985_display_resources resources;
    /* Every display block the console touches lives in the 32 MiB window
     * starting at 0x14000000: mutex 0x14001000, DSI 0x1420a000, OVL0
     * 0x14402000, OVL1 0x14602000 (mt6989-display_resources.c). */
    if (!io || mt6985_display_resources(tree, &resources)) return -1;
    *io = (struct lk_memory_range){0x14000000, 0x02000000};
    return 0;
}

int mt6989_xnu_describe(struct lk_adt_writer *w, const struct lk_xnu_environment *env)
{
    struct lk_secure_rng_config rng;
    struct mt6985_display_resources display;
    struct lk_memory_range ufs;
    if (!env || !env->random_seed || !env->framebuffer ||
        lk_simplefb_validate(env->framebuffer) ||
        lk_platform_secure_rng_config(env->tree, &rng) ||
        mt6985_display_resources(env->tree, &display) || mt6989_ufs_resources(env->tree,&ufs)) return -1;
    const struct lk_framebuffer *fb = env->framebuffer;
    /* "yukino,arm-sec-rng" names the protocol, not a SoC: live.dts hwrng is
     * compatible "arm,sec-rng", methods "smc", method-fid [02 6a]. The MT6985
     * name is kept as an alias so the existing corot ADT consumer is unchanged.
     */
    if (lk_adt_begin(w, "yukino-entropy") ||
        lk_adt_string(w, "compatible", "yukino,arm-sec-rng") ||
        lk_adt_property(w, "method-fid", &rng.fid, 4) ||
        lk_adt_property(w, "argument", &rng.argument, 4) || lk_adt_end(w) ||
        lk_adt_begin(w, "yukino-framebuffer") ||
        lk_adt_string(w, "compatible", "mediatek,mt6989-inherited-display") ||
        lk_adt_u64_pair(w, "reg", fb->base, fb->size) ||
        lk_adt_property(w, "width", &fb->width, 4) ||
        lk_adt_property(w, "height", &fb->height, 4) ||
        lk_adt_property(w, "stride", &fb->stride, 4) ||
        lk_adt_property(w, "format", &fb->format, 4)) return -1;
    const struct lk_memory_range banks[] = {display.ovl, display.dsi, display.mutex,
        display.ovl_mutex, display.side_mutex, display.side_ovl_mutex, display.side_ovl};
    unsigned char registers[7 * 16];
    for (unsigned i = 0; i < 7; ++i)
        for (unsigned j = 0; j < 8; ++j) {
            registers[i * 16 + j] = banks[i].base >> (j * 8);
            registers[i * 16 + 8 + j] = banks[i].size >> (j * 8);
        }
    lk_u32 read_only=env->root_partition ? 0:1;
    return lk_adt_property(w, "display-reg", registers, sizeof(registers)) || lk_adt_end(w) ||
        lk_adt_begin(w,"yukino-storage") || lk_adt_string(w,"compatible","mediatek,mt8183-ufshci") ||
        lk_adt_u64_pair(w,"reg",ufs.base,ufs.size) ||
        (env->root_partition && lk_adt_string(w,"root-partition",env->root_partition)) ||
        lk_adt_property(w,"read-only",&read_only,sizeof(read_only)) || lk_adt_end(w) ||
        lk_device_xnu_touch(w,env) || lk_device_xnu_power(w,env) || lk_device_xnu_wifi(w,env);
}
#endif

void lk_platform_xnu_profile(struct lk_xnu_profile *profile)
{
    if (!profile) return;
    *profile = (struct lk_xnu_profile){0};
    profile->model = "YukinoXNU MT6989";
    profile->compatible = "mediatek,mt6989";
    profile->resources = mt6989_xnu_resources;
#ifdef LK_XNU_BOOTSTRAP
    /* The loader now brings up all eight PEs through the PSCI affinity map
     * above and retires the secondaries before the kernel. Keep the XNU
     * handoff single-CPU for now: the ADT emits only the boot CPU and the
     * payload still carries cpus=1.
     */
    profile->single_cpu = 1;
    profile->psci_method = LK_PSCI_SMC;
#ifndef LK_UNIXNU_D83
    /* Only the legacy kernel consumes /yukino-memory/usable-ranges.
     * UniXNU gets a single contiguous extent bounded by the next hole. */
    profile->sparse_memory = 1;
#endif
    profile->describe = mt6989_xnu_describe;
    profile->trace_io = mt6989_xnu_trace_io;
    profile->unavailable = 0;
#else
    profile->unavailable = "MT6989 XNU: select the native bring-up build";
#endif
}
