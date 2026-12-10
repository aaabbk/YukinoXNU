/* XNU-side inherited display handoff for MT6989 (RMX5060).
 *
 * The loader does not reprogram clocks, routing, DSC, PHY, panel power or
 * backlight. This file adopts the scanout the bootloader left running, using
 * the same OVL/DSI/mutex model as MT6985 (the register maps match, which is
 * why devices/realme/RE6022L1/display/display.mk reuses the MT6985 frame
 * submission code with this SoC's FDT resource map).
 */
#include <lk/xnu_console.h>
#include <lk/xnu_trace.h>
#include <platform/display.h>
#include <libsa/string.h>
#include <pexpert/device_tree.h>
#include <console/video_console.h>

/* video_console.c owns the mapping of the console framebuffer that
 * initialize_screen() created; its physical base is our scanout base, so the
 * unselected OVL layer (same mblock, different offset) is reachable from it. */
extern struct vc_info vinfo;

/* The stage ring is defined by arm_vm_init.c and only exists in the kernel
 * build; a weak reference keeps the host unit tests linkable. Recording the
 * verdict here is what lets a black panel be named exactly instead of guessed:
 * the panel goes dark during the boot, so the sticky slot is read back on the
 * next boot, after the watchdog's warm reset. */
extern void yukino_stage(unsigned stage) __attribute__((weak));
#define YUKINO_STAGE(x) do { if (yukino_stage != 0) yukino_stage(x); } while (0)

static struct mt6985_display_scanout scanout;
static struct mt6985_display_view view;

int yukino_display_prepare(yukino_console_mapper map)
{
    DTEntry node; const void *value; unsigned size;
    if (SecureDTLookupEntry(NULL, "/yukino-framebuffer", &node) != kSuccess ||
        SecureDTGetProperty(node, "compatible", &value, &size) != kSuccess ||
        size != sizeof("mediatek,mt6989-inherited-display") ||
        memcmp(value, "mediatek,mt6989-inherited-display", size) ||
        SecureDTGetProperty(node, "display-reg", &value, &size) != kSuccess || size != 112) return -1;
    struct lk_memory_range banks[7];
    memcpy(banks, value, sizeof(banks));
    /* mt6989-display_resources.c: OVL0 0x14402000, DSI0 0x1420a000,
     * mutex0 0x14001000, ovl_mutex 0x14401000, side_mutex 0x14201000,
     * side_ovl_mutex 0x14601000, OVL1 0x14602000. OVL1 is optional: the
     * handoff adopts it only when the live mutex state proves it active, so an
     * absent (zero) range is accepted for index 6 only.
     */
    const lk_u64 expected[] = {0x14402000, 0x1420a000, 0x14001000,
        0x14401000, 0x14201000, 0x14601000, 0x14602000};
    volatile lk_u32 *mapped[7];
    for (unsigned i = 0; i < 7; ++i) {
        if (i == 6 && !banks[i].base && !banks[i].size) { mapped[i] = 0; continue; }
        if (banks[i].base != expected[i] || banks[i].size != 0x1000) return -1;
        mapped[i] = (volatile lk_u32 *)map(banks[i].base, banks[i].size, 0);
        if (!mapped[i]) return -1;
    }
    view = (struct mt6985_display_view){mapped[0], mapped[1], mapped[2],
        mapped[3], mapped[4], mapped[5], mapped[6]};
    return 0;
}

int yukino_display_activate(const struct lk_framebuffer *fb)
{
    YUKINO_STAGE(0x60);
    yukino_trace_stage(0x31);
    if (yukino_trace_active()) {
        volatile lk_u32 *banks[] = {view.ovl,view.dsi,view.mutex,view.ovl_mutex,
            view.side_mutex,view.side_ovl_mutex,view.side_ovl};
        const lk_u32 offsets[] = {0x0c,0x0c,0x30,0x30,0x30,0x30,0x0c};
        for (unsigned i = 0; i < 7; ++i) {
            yukino_trace_stage(0x40 + i);
            if (!banks[i]) { yukino_trace_values(0xfb, i, 0, 0); continue; }
            lk_u32 value = banks[i][offsets[i] / 4];
            yukino_trace_values(0xfb, i, (lk_uptr)banks[i] + offsets[i], value);
        }
    }
    const struct lk_memory_range reservation = {fb->base, fb->size};
    struct lk_framebuffer actual;
    int status = mt6985_display_capture(&view, &reservation, &scanout);
    if (status) {
        yukino_trace_values(0xfb, 0x31, (lk_u64)status, scanout.refusal);
        return -1;
    }
    YUKINO_STAGE(0x61);
    yukino_trace_stage(0x32);
    actual = scanout.framebuffer;
    if (actual.width != fb->width) {
        YUKINO_STAGE(0x62);
        status = mt6985_display_canvas(&scanout, fb->width, fb->height, &actual);
        if (status) {
            yukino_trace_values(0xfb, 0x32, (lk_u64)status, scanout.refusal);
            return -1;
        }
    }
    yukino_trace_stage(0x33);
    if (actual.base != fb->base || actual.width != fb->width || actual.height != fb->height ||
        actual.stride != fb->stride || actual.format != fb->format) {
        yukino_trace_values(0xfb, 0x33, (lk_u64)actual.width << 32 | actual.height,
            (lk_u64)actual.stride << 32 | actual.format);
        return -1;
    }
    yukino_trace_stage(0x34);
    {
        int opaque_status = mt6985_display_opaque(&scanout);
        if (opaque_status == 0) {
            YUKINO_STAGE(0x63);
        } else {
            YUKINO_STAGE(0x64);
            YUKINO_STAGE((unsigned)opaque_status & 0xffu);
        }
        return opaque_status;
    }
}

/* The overlay LK programmed scans out two full-screen physical layers. The
 * loader keeps them identical by copying the console buffer into the layer it
 * did not select before every submission (devices/realme/RE6022L1/display/
 * framebuffer.c); the kernel inherits that scanout and must keep doing the
 * same, or the unselected layer keeps showing the last bootloader frame and
 * hides everything the kernel draws.
 *
 * Both layers live in the same 40 MiB mblock-15-framebuffer, and
 * initialize_screen() mapped the whole v_length, so the other layer needs no
 * second mapping: it is vinfo.v_baseaddr + (phys - vinfo.v_physaddr).
 *
 * The address pair is read exactly like the vendor's read_phy_layer_addr()
 * (mtk_disp_ovl.c): ADDR(n) = 0xf40 + 0x20n holds the low word and
 * ADDR_MSB(n) = 0xf4c + 0x20n holds bits 32..35.
 */
#define YUKINO_OVL_ADDR(n)     (0xf40u + 0x20u * (n))
#define YUKINO_OVL_ADDR_MSB(n) (0xf4cu + 0x20u * (n))

static volatile unsigned char *mirror_pixels;
static lk_u32 mirror_bytes;
static int mirror_state; /* 0 not probed, 1 mirroring, -1 disabled */

static void
yukino_display_probe_mirror(void)
{
    const struct lk_framebuffer *fb = &scanout.framebuffer;
    const lk_u32 other = scanout.layer ? 0u : 1u;
    const lk_u32 low = scanout.view.ovl[YUKINO_OVL_ADDR(other) / 4];
    const lk_u32 high = scanout.view.ovl[YUKINO_OVL_ADDR_MSB(other) / 4];
    const lk_u64 phys = ((lk_u64)(high & 0xfu) << 32) | low;
    const lk_u64 bytes = (lk_u64)fb->stride * fb->height;

    mirror_state = -1;
    /* Accept it only inside the reservation the console already maps. An
     * address outside it is a different pipe, not this panel's companion. */
    if (!phys || phys == fb->base || phys < fb->base ||
        phys + bytes > fb->base + fb->size) return;
    if (!vinfo.v_baseaddr || vinfo.v_physaddr != fb->base ||
        bytes > (lk_u64)vinfo.v_rowbytes * vinfo.v_height || bytes > 0xffffffffu) return;
    mirror_pixels = (volatile unsigned char *)(lk_uptr)(vinfo.v_baseaddr + (phys - fb->base));
    mirror_bytes = (lk_u32)bytes;
    mirror_state = 1;
    YUKINO_STAGE(0x6a);
}

static void
yukino_display_mirror(void)
{
    const volatile lk_u64 *src;
    volatile lk_u64 *dst;
    lk_u32 i;

    if (mirror_state == 0) yukino_display_probe_mirror();
    if (mirror_state != 1 || !mirror_pixels || !vinfo.v_baseaddr) return;
    src = (const volatile lk_u64 *)(lk_uptr)vinfo.v_baseaddr;
    dst = (volatile lk_u64 *)mirror_pixels;
    for (i = 0; i < mirror_bytes / 8u; ++i) dst[i] = src[i];
    __asm__ volatile("dsb sy" ::: "memory");
}

int yukino_display_present(void)
{
    static int announced;
    static unsigned failures;
    int status;

    /* Both layers are enabled, so the picture must exist in both before the
     * frame is pushed. */
    yukino_display_mirror();
    status = mt6985_display_present(&scanout);
    if (status) {
        /* Retry the complete sequence without the revalidation pass. The
         * comparison in validate_scanout() reads live registers that the first
         * submission itself just changed, so on a second frame it can only
         * refuse; the loader never compared state mid-boot for the same
         * reason. */
        status = mt6985_display_present_flags(&scanout, MT6985_PRESENT_ALL);
    }
    if (!announced) {
        announced = 1;
        YUKINO_STAGE(0x66);
        if (status == 0) {
            YUKINO_STAGE(0x67);
        } else {
            YUKINO_STAGE(0x68);
            YUKINO_STAGE((unsigned)status & 0xffu);
        }
    }
    if (status && failures < 3) {
        /* Keep the refusal code readable from the menu after the warm reset:
         * the panel is dark exactly when this is the only channel left. */
        ++failures;
        YUKINO_STAGE(0x69);
        YUKINO_STAGE((unsigned)scanout.refusal & 0xffu);
    }
    return status;
}
