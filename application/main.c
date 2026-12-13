#include <lk/boot.h>
#include <lk/bootconfig.h>
#include <lk/decode_window.h>
#include <lk/fdt.h>
#include <lk/gzip.h>
#include <lk/memory_map.h>
#include <lk/platform.h>
#include <lk/device.h>
#include <lk/log.h>
#include <lk/pstore.h>
#include <lk/cpu.h>
#include <lk/font.h>
#include <lk/hardware.h>
#include <lk/smp.h>
#include <lk/logview.h>
#include <lk/memu.h>
#include <lk/xnu.h>
#include <lk/xnu_payload.h>
#include <lk/xnu_trace.h>
#include <lk/probe.h>
#ifdef LK_DIAGNOSTIC_IRQ
#include <lk/gic.h>
#endif
#include <lk/entropy.h>
#if defined(LK_DIAGNOSTIC_RNG) || defined(LK_PLATFORM_SECURE_RNG)
#include <lk/secure_rng.h>
#endif

extern char __image_start[] __attribute__((visibility("hidden")));
extern char __image_end[] __attribute__((visibility("hidden")));
extern char __core_end[] __attribute__((visibility("hidden")));

volatile struct lk_boot_status lk_boot_status;
static struct lk_memory_map memory_map;
/* Fixed windows this loader keeps for itself, in the order a product declared
 * them. A reserved range that is one of these is not a foreign owner. */
static struct lk_memory_range staging_windows[4];
static lk_u32 staging_count;
static struct lk_fdt boot_tree;
static struct lk_fb_console framebuffer_console;
static struct lk_fb_glyph_cache glyph_cache __attribute__((section(".scratch"), aligned(8)));
static lk_u32 counter_frequency;
static lk_u64 boot_ticks, first_frame_us;
static struct lk_hardware_info hardware;
static struct lk_smp_result smp_result;
static struct lk_xnu_boot xnu_boot;
static struct lk_memu boot_menu;
static struct lk_memu_entry boot_entries[3];
static struct lk_memu_entry advanced_entries[6];
#if defined(LK_XNU_BOOTSTRAP) && defined(LK_DEBUG)
/* The capsule cannot use the loader's note helper: only the core image is
 * mapped after the handoff. It can, however, write the pstore slot directly
 * while the MMU is still off, because then every address is physical and the
 * slot page is plain DRAM. With translation on, the slot is not mapped and a
 * blind store would fault inside the fault handler, so it is skipped. */
static void trace_note(lk_u64 stage, lk_u64 a, lk_u64 b, lk_u64 c)
{
    lk_u64 sctlr;
    __asm__ volatile("mrs %0, sctlr_el1" : "=r"(sctlr));
    if (sctlr & 1) return;
    char text[96];
    const char *digits = "0123456789abcdef";
    const char *head = "trace stage=";
    lk_u32 at = 0;
    while (head[at]) { text[at] = head[at]; ++at; }
    text[at++] = digits[(stage >> 4) & 15];
    text[at++] = digits[stage & 15];
    const lk_u64 values[3] = {a, b, c};
    for (lk_u32 v = 0; v < 3; ++v) {
        text[at++] = ' ';
        text[at++] = (char)('a' + v);
        text[at++] = '=';
        lk_u32 width = (values[v] >> 32) ? ((values[v] >> 48) ? 16 : 12) : 8;
        for (lk_u32 i = 0; i < width; ++i)
            text[at++] = digits[(values[v] >> ((width - 1 - i) * 4)) & 15];
    }
    volatile lk_u32 *header = (volatile lk_u32 *)(lk_uptr)(0x480b0000UL + 28UL * 0x1000UL);
    volatile unsigned char *data = (volatile unsigned char *)header + 12;
    lk_u32 length = 0;
    for (lk_u32 i = 0; i < at; ++i) data[length++] = (unsigned char)text[i];
    data[length++] = '\n';
    header[2] = length;
    header[1] = 0;
    header[0] = 0x43474244U;
    __asm__ volatile("dsb sy" ::: "memory");
}

/* One value per line, and only as many digits as the value actually needs:
 * a 16-digit triple wraps on an 84-column panel and cannot be read back
 * reliably, which is the only thing this line exists for. */
static void trace_number(char tag, lk_u64 value)
{
    char line[] = "YukinoXNU: a=0000000000000000\n";
    lk_u32 at = sizeof("YukinoXNU: a=") - 1;
    line[at - 2] = tag;
    lk_u32 digits = (value >> 32) ? ((value >> 48) ? 16 : 12) : 8;
    for (lk_u32 i = 0; i < digits; ++i)
        line[at + i] = "0123456789abcdef"[(value >> ((digits - 1 - i) * 4)) & 15];
    line[at + digits] = '\n';
    line[at + digits + 1] = 0;
    lk_simplefb_puts(line, &framebuffer_console);
}

/* Retained LK capsule: no FDT, allocation, serial or persistent-memory access.
 * Kernel bootstrap maps only this capsule, its pixels and display registers. */
static void xnu_early_trace(lk_u64 stage, lk_u64 esr, lk_u64 elr, lk_u64 far)
{
    if (stage >= 0x100 && stage <= 0x1ff) {
        char text[] = {(char)stage, 0};
        lk_simplefb_puts(text, &framebuffer_console); return;
    }
    char line[] = "YukinoXNU: stage=00\n";
    line[sizeof("YukinoXNU: stage=")-1] = "0123456789abcdef"[(stage >> 4) & 15];
    line[sizeof("YukinoXNU: stage=")] = "0123456789abcdef"[stage & 15];
    lk_simplefb_puts(line, &framebuffer_console);
    /* 0x60..0x6f carries the page-table walk results and 0x77..0x7f carries
     * the topology-window values, so both ranges print their numbers. The walk
     * range ends at 0x6f, not 0x65: 0x66 reports the sidecar count and the
     * role of entry 1, and gating it out printed a bare "stage=66" line that
     * looked like a missing probe instead of a probe that ran. */
    if ((stage >= 0xfb && stage <= 0xfd) || (stage >= 0xe0 && stage <= 0xe3) || stage==0x42 ||
        stage == 0x43 || stage == 0x51 || stage == 0x52 || stage == 0x53 ||
        (stage >= 0x60 && stage <= 0x6f) || (stage >= 0x77 && stage <= 0x7f) ||
        (stage >= 0x20 && stage <= 0x2f) ||
        stage == 0x5f || stage == 0xff || elr) {
        trace_number('a', esr);
        trace_number('b', elr);
        trace_number('c', far);
        trace_note(stage, esr, elr, far);
    }
}
#endif
static _Noreturn void main_continue(void);

static lk_u64 trace_phase(const char *name, lk_u64 start)
{
#ifdef LK_DEBUG
    lk_u64 now = lk_cpu_ticks();
    if (name) lk_debug_event(name, lk_cpu_ticks_to_us(now - start, counter_frequency));
    return now;
#else
    (void)name; (void)start;
    return 0;
#endif
}

static int in_ram(struct lk_memory_range range)
{
    for (lk_u32 i = 0; i < memory_map.bank_count; ++i)
        if (lk_memory_range_contains(&memory_map.banks[i], &range)) return 1;
    return 0;
}

static int overlaps_boot_data(struct lk_memory_range range,
                              const struct lk_memory_range *extra, lk_u32 count)
{
    if (!range.size || range.size > ~(lk_u64)0 - range.base) return 1;
    for (lk_u32 i = 0; i < count; ++i)
        if (extra[i].size > ~(lk_u64)0 - extra[i].base ||
            (range.base < extra[i].base + extra[i].size &&
             extra[i].base < range.base + range.size)) return 1;
    return 0;
}
#ifdef LK_DIAGNOSTIC_DISPLAY
static int native_present_needed;
static lk_u32 console_frames;

static void present_console(void *context)
{
    (void)context;
#if defined(__aarch64__) && defined(LK_XNU_BOOTSTRAP)
    /* A sparse bootstrap framebuffer retains its original normal-WB mapping.
     * LK itself enters M=C=0; only the temporary MMU-enabled XNU trace needs
     * cache cleaning. Never change its TTE to an incompatible memory type. */
    lk_u64 el,control,ctr;
    __asm__ volatile("mrs %0,CurrentEL":"=r"(el));
    if(el==4){
        __asm__ volatile("mrs %0,sctlr_el1":"=r"(control));
        if((control&5)==5){
            __asm__ volatile("mrs %0,ctr_el0":"=r"(ctr));
            lk_u64 line=4ULL<<((ctr>>16)&15);
            lk_u64 begin=framebuffer_console.framebuffer.base;
            lk_u64 end=begin+framebuffer_console.framebuffer.size;
            for(lk_u64 p=begin&~(line-1);p<end;p+=line)
                __asm__ volatile("dc cvac,%0"::"r"(p):"memory");
            __asm__ volatile("dsb sy":::"memory");
        }
    }
#endif
    if (!console_frames) lk_debug_event("display.first_frame.begin", lk_boot_status.stage);
    int status = lk_device_framebuffer_present();
    if (!status) {
        if (!console_frames) {
            first_frame_us = lk_cpu_ticks_to_us(lk_cpu_ticks() - boot_ticks, counter_frequency);
            lk_debug_event("display.first_frame.done", lk_boot_status.stage);
        }
        ++console_frames;
        return;
    }
    /* No sink recursion or repeated long waits if the panel stops responding.
     * RAM/pstore logging continues without further command-panel submissions.
     */
    lk_simplefb_set_present(&framebuffer_console, 0, 0);
    lk_boot_status.framebuffer_status = 4;
    lk_debug_event("display.present.status", (lk_u64)status);
    lk_log_write("YukinoXNU: live console refresh stopped; frame unconfirmed\n");
}
#endif

static _Noreturn void lk_halt(void)
{
    __asm__ volatile("dsb sy" ::: "memory");
    for (;;) {
        __asm__ volatile("wfe");
    }
}

#ifdef LK_MEMU_MIUIX
/* Local wrappers keep the function pointers in this translation unit and
 * avoid GOT entries in the PIE bootloader. */
static void render_miuix(const struct lk_memu *menu, void *context)
{
    lk_memu_render_miuix(menu, context);
}

static void render_idle(void *context)
{
    lk_memu_idle_miuix(context);
}
#endif

static void inspect_fdt(lk_u64 address)
{
    lk_u64 phase_ticks = trace_phase(0, 0);
    lk_debug_event("fdt.address", address);
    lk_boot_status.fdt_status = 1;
    lk_boot_status.memory_status = 1;
    lk_boot_status.framebuffer_status = 0;
    if (!address || (address & 7) ||
        lk_fdt_open((const void *)(lk_uptr)address, LK_FDT_MAX_SIZE, &boot_tree)) {
        lk_puts("YukinoXNU: invalid bootloader FDT\n");
        return;
    }
    lk_boot_status.fdt_status = 0;
    lk_boot_status.fdt_size = boot_tree.total_size;
    lk_puts("YukinoXNU: bootloader FDT validated\n");
    struct lk_memory_range extra[8] = {
        {lk_boot_status.image_base, lk_boot_status.image_size},
        {address, boot_tree.total_size},
    };
    lk_u32 extra_count = 2, platform_count = 0;
    lk_u64 start = 0, end = 0;
    int start_status = lk_fdt_chosen_u64(&boot_tree, "linux,initrd-start", &start);
    int end_status = lk_fdt_chosen_u64(&boot_tree, "linux,initrd-end", &end);
    if (start_status != -2 || end_status != -2) {
        if (start_status || end_status || start >= end) {
            lk_puts("YukinoXNU: invalid initrd bounds; memory plan refused\n");
            return;
        }
        lk_boot_status.initrd_start = start;
        lk_boot_status.initrd_end = end;
        extra[extra_count++] = (struct lk_memory_range){start, end - start};
        lk_puts("YukinoXNU: initrd located (not loaded)\n");
#ifdef LK_DEBUG
        lk_puts("YukinoXNU: initrd start="); lk_puthex(start);
        lk_puts(" end="); lk_puthex(end);
        lk_puts(" bytes="); lk_putdec(end - start); lk_puts("\n");
#endif
        /* Android payloads ride in the boot ramdisk inside this region. */
        lk_platform_android_notify(&boot_tree);
    }
#ifdef LK_DEBUG
    else lk_puts("YukinoXNU: initrd absent from FDT\n");
#endif
    struct lk_framebuffer framebuffer;
    int framebuffer_status = lk_device_framebuffer(&boot_tree, &framebuffer);
    lk_debug_event("framebuffer.metadata.status", (lk_u64)framebuffer_status);
    if (!framebuffer_status && lk_simplefb_validate(&framebuffer)) framebuffer_status = -1;
    if (!framebuffer_status) {
        if (overlaps_boot_data((struct lk_memory_range){framebuffer.base, framebuffer.size},
                                extra, extra_count)) framebuffer_status = -1;
        if (!framebuffer_status) {
            extra[extra_count++] = (struct lk_memory_range){framebuffer.base, framebuffer.size};
        }
    }
    if (lk_platform_reserved(&boot_tree, extra + extra_count, 8 - extra_count, &platform_count) ||
        platform_count > 8 - extra_count ||
        lk_device_memory_discover(&boot_tree, extra, extra_count + platform_count, &memory_map)) {
        lk_puts("YukinoXNU: unsupported or invalid memory description\n");
        return;
    }
    lk_boot_status.memory_status = 0;
    /* The loader owns its own image. An embedded XNU/Android payload lives
     * inside it, and the payload source must be reserved RAM (lk_xnu_prepare
     * refuses anything else), so publish the image as reserved before the plan
     * is final. Without this the embedded path would either be rejected as
     * "not reserved RAM" or, worse, XNU could be allocated over the loader
     * that is still executing. */
    {
        lk_u64 image_base = (lk_u64)(lk_uptr)__image_start;
        lk_u64 image_size = (lk_u64)(lk_uptr)__image_end - image_base;
        int add = lk_memory_add_range(memory_map.reserved, &memory_map.reserved_count,
                                      LK_MEMORY_MAX_RESERVED, image_base, image_size);
        int fin = add ? add : lk_memory_finalize(&memory_map);
        if (add || fin) {
            lk_puts("YukinoXNU: loader image reservation failed add=");
            lk_putdec((unsigned)(add < 0 ? -add : add));
            lk_puts(" finalize=");
            lk_putdec((unsigned)(fin < 0 ? -fin : fin));
            lk_puts("\n");
            lk_boot_status.memory_status = 1;
        }
    }
    /* Addresses this product writes at fixed offsets are not free RAM just
     * because the bootloader never mentioned them. Publish them here, before
     * any later claimant walks the map: lk_xnu_prepare takes the lowest fitting
     * range, so a staging window left unclaimed above this image is consumed by
     * the first XNU allocation that needs the space, and the chainload that
     * follows is then refused as "not usable RAM" with no hint why. */
    {
        struct lk_memory_range fixed[4];
        int count = lk_platform_staging_reserve(fixed, 4);
        for (int i = 0; count > 0 && i < count; ++i) {
            int add = lk_memory_add_range(memory_map.reserved, &memory_map.reserved_count,
                                          LK_MEMORY_MAX_RESERVED, fixed[i].base, fixed[i].size);
            int fin = add ? add : lk_memory_finalize(&memory_map);
            if (add || fin) {
                lk_puts("YukinoXNU: staging reservation failed base=");
                lk_puthex(fixed[i].base);
                lk_puts(" add=");
                lk_putdec((unsigned)(add < 0 ? -add : add));
                lk_puts(" finalize=");
                lk_putdec((unsigned)(fin < 0 ? -fin : fin));
                lk_puts("\n");
                lk_boot_status.memory_status = 1;
                break;
            }
            if (staging_count < sizeof(staging_windows) / sizeof(staging_windows[0]))
                staging_windows[staging_count++] = fixed[i];
        }
    }
    if (lk_boot_status.initrd_start) {
        struct lk_memory_range probe =
            {lk_boot_status.initrd_start, 1};
        for (lk_u32 i = 0; i < memory_map.bank_count; ++i) {
            if (!lk_memory_range_contains(&memory_map.banks[i], &probe)) continue;
            lk_boot_status.initrd_scan_end =
                memory_map.banks[i].base + memory_map.banks[i].size;
            break;
        }
    }
#ifdef LK_DEBUG
    if (lk_boot_status.initrd_scan_end) {
        lk_puts("YukinoXNU: initrd bank end=");
        lk_puthex(lk_boot_status.initrd_scan_end);
        lk_puts("\n");
    }
#endif
    lk_debug_event("memory.planned", memory_map.total_ram);
    phase_ticks = trace_phase("boot.metadata_us", phase_ticks);
#ifdef LK_DIAGNOSTIC_RAMOOPS
    struct lk_memory_range persistent;
    int persistent_status = lk_device_persistent_console(&boot_tree, &persistent);
    const char *persistent_stage = "profile";
    if (!persistent_status) {
        if (!in_ram(persistent)) { persistent_status = -1; persistent_stage = "RAM bounds"; }
        if (overlaps_boot_data(persistent, extra, extra_count)) {
            persistent_status = -1; persistent_stage = "overlap";
        }
        if (!persistent_status) {
            persistent_stage = "bind";
            persistent_status = lk_log_persist_attach(
                (volatile void *)(lk_uptr)persistent.base, (lk_u32)persistent.size);
            if (persistent_status) {
                volatile void *mapping = (volatile void *)(lk_uptr)persistent.base;
                struct lk_pstore_header header;
                if (!lk_pstore_console_read_header(mapping, (lk_u32)persistent.size, &header)) {
                    lk_puts("YukinoXNU: ramoops header sig="); lk_puthex(header.signature);
                    lk_puts(" start="); lk_puthex(header.start);
                    lk_puts(" size="); lk_puthex(header.size); lk_puts("\n");
                    if (!lk_pstore_console_prepare_empty(mapping, (lk_u32)persistent.size)) {
                        persistent_status = lk_log_persist_attach(mapping, (lk_u32)persistent.size);
                        if (!persistent_status) lk_puts("YukinoXNU: initialized empty corot ramoops header\n");
                    }
                }
            }
        }
    }
    if (persistent_status) {
        lk_puts("YukinoXNU: persistent console refused at "); lk_puts(persistent_stage);
        lk_puts(" status="); lk_puthex((lk_u64)persistent_status); lk_puts("\n");
    } else lk_puts("YukinoXNU: corot ramoops diagnostic v1 attached\n");
    lk_debug_event("pstore.status", (lk_u64)persistent_status);
#endif
#ifdef LK_DIAGNOSTIC_WATCHDOG
    lk_platform_watchdog_diagnostic(&boot_tree);
#endif
#ifdef LK_DIAGNOSTIC_DISPLAY
    if (framebuffer_status == -2) {
        lk_debug_event("display.handoff.begin", 0);
        framebuffer_status = lk_device_framebuffer_handoff(&boot_tree, &framebuffer);
        lk_debug_event("display.handoff.status", (lk_u64)framebuffer_status);
        if (!framebuffer_status && lk_simplefb_validate(&framebuffer)) framebuffer_status = -1;
        if (!framebuffer_status) {
            if (overlaps_boot_data((struct lk_memory_range){framebuffer.base, framebuffer.size},
                                    extra, extra_count)) framebuffer_status = -1;
            if (!framebuffer_status) {
                /* Native scanout is discovered after the initial memory plan.
                 * Exclude its entire canvas before any XNU allocation. */
                int add = lk_memory_add_range(memory_map.reserved,
                        &memory_map.reserved_count, LK_MEMORY_MAX_RESERVED,
                        framebuffer.base, framebuffer.size);
                int fin = add ? add : lk_memory_finalize(&memory_map);
                if (add || fin) {
                    lk_boot_status.memory_status = 1;
                    lk_puts("YukinoXNU: framebuffer reservation failed add=");
                    lk_putdec((unsigned)(add < 0 ? -add : add));
                    lk_puts(" finalize=");
                    lk_putdec((unsigned)(fin < 0 ? -fin : fin));
                    lk_puts("\n");
                }
                native_present_needed = 1;
            }
        }
    }
#endif
    /* One line that answers the only question a refusal can raise: did the
     * plan come out empty, or is a specific window missing? Counts are enough;
     * the loader must not depend on a second boot to explain itself. */
    lk_puts("YukinoXNU: memory banks=");
    lk_putdec(memory_map.bank_count);
    lk_puts(" reserved=");
    lk_putdec(memory_map.reserved_count);
    lk_puts(" usable=");
    lk_putdec(memory_map.usable_count);
    lk_puts(" status=");
    lk_putdec((unsigned)(lk_boot_status.memory_status ? 1 : 0));
    lk_puts("\n");
    phase_ticks = trace_phase("boot.platform_us", phase_ticks);
    if (!framebuffer_status) {
        lk_u32 scale = LK_FONT_DEFAULT_SCALE;
        if (!in_ram((struct lk_memory_range){framebuffer.base, framebuffer.size}) ||
            lk_simplefb_bind(&framebuffer_console, &framebuffer,
                (void *)(lk_uptr)framebuffer.base, framebuffer.size, scale)) {
            framebuffer_status = -1;
        } else {
            (void)lk_simplefb_set_glyph_cache(&framebuffer_console, &glyph_cache);
#ifdef LK_DIAGNOSTIC_DISPLAY
            if (native_present_needed)
                lk_simplefb_set_present(&framebuffer_console, present_console, 0);
#endif
            if (counter_frequency) lk_simplefb_set_clock(&framebuffer_console, lk_cpu_ticks);
            lk_debug_event("framebuffer.first_row.begin", framebuffer.base);
            /* A native scanout is inherited from another owner, and its buffer
             * still carries that owner's picture. lk_simplefb_begin() publishes
             * the first text row before erasing the rest, which leaves the
             * panel showing the previous splash below the cursor: RMX5060 came
             * up as one loader line over the stock realme screen. Erasing the
             * whole canvas up front is correct when every pixel of this buffer
             * is about to become the loader's. */
            if (native_present_needed) lk_simplefb_clear(&framebuffer_console);
            else lk_simplefb_begin(&framebuffer_console);
            framebuffer_status = lk_log_attach(lk_simplefb_puts, &framebuffer_console);
            lk_simplefb_flush(&framebuffer_console);
            lk_debug_event("framebuffer.background.complete", !framebuffer_console.clear_from);
            /* Log only, no policy: the arm64e gate is decided from these two
             * registers, and a photo of the panel answers it without a rebuild. */
            lk_xnu_pac_report();
            lk_simplefb_flush(&framebuffer_console);
        }
    }
#ifdef LK_DIAGNOSTIC_PAINT
    /* Bring-up proof: if LK reached a usable framebuffer, fill the whole
     * canvas with all-ones (white in every supported pixel format), clean it
     * to the point of coherency, submit one frame and stop. A dead screen
     * after this image proves LK never executed on the device. */
    if (!framebuffer_status) {
        volatile lk_u64 *words = (volatile lk_u64 *)(lk_uptr)framebuffer_console.framebuffer.base;
        lk_u64 bytes = framebuffer_console.framebuffer.size & ~(lk_u64)7;
        for (lk_u64 i = 0; i < bytes / 8; ++i) words[i] = ~(lk_u64)0;
        lk_u64 ctr;
        __asm__ volatile("mrs %0,ctr_el0" : "=r"(ctr));
        lk_u64 line = 4ULL << ((ctr >> 16) & 15);
        lk_u64 end = framebuffer_console.framebuffer.base + bytes;
        for (lk_u64 a = framebuffer_console.framebuffer.base & ~(line - 1); a < end; a += line)
            __asm__ volatile("dc cvac,%0" ::"r"(a) : "memory");
        __asm__ volatile("dsb sy" ::: "memory");
#ifdef LK_DIAGNOSTIC_DISPLAY
        (void)lk_device_framebuffer_present();
#endif
        lk_halt();
    }
#endif
    if (lk_boot_status.framebuffer_status != 4)
        lk_boot_status.framebuffer_status = !framebuffer_status ? 1 : framebuffer_status == -2 ? 2 : 3;
    (void)trace_phase("boot.replay_us", phase_ticks);
    if (!framebuffer_status) {
        lk_puts("YukinoXNU: simplefb console attached\n");
    }
    else if (framebuffer_status == -2) lk_puts("YukinoXNU: no simple-framebuffer description; screen log unavailable\n");
    else lk_puts("YukinoXNU: framebuffer description refused\n");
    lk_boot_status.ram_bytes = memory_map.total_ram;
    lk_boot_status.usable_bytes = memory_map.total_usable;
    lk_boot_status.reserved_ranges = memory_map.reserved_count;
    lk_boot_status.dynamic_requests = memory_map.dynamic_count;
}

/* Reason shown beneath the disabled Android entry. The initrd size in MiB
 * distinguishes a stock-shaped (short) initrd from a fully delivered one,
 * which is what tells a truncated vendor ramdisk apart from a scan fault. */
const char *lk_platform_android_detail(void);
static char *append_decimal(char *p, lk_u64 value)
{
    char digits[20];
    unsigned count = 0;
    if (!value) { *p++ = '0'; return p; }
    while (value) { digits[count++] = (char)('0' + value % 10); value /= 10; }
    while (count) *p++ = digits[--count];
    return p;
}

static const char *android_reason_string(void)
{
    static char reason[64];
    char *p = reason;
    const char *text = "absent; ";
    while (*text) *p++ = *text++;
    if (lk_boot_status.initrd_end > lk_boot_status.initrd_start) {
        text = "initrd ";
        while (*text) *p++ = *text++;
        p = append_decimal(p,
            (lk_boot_status.initrd_end - lk_boot_status.initrd_start) >> 20);
        *p++ = 'M';
    } else {
        text = "no initrd";
        while (*text) *p++ = *text++;
    }
    const char *detail = lk_platform_android_detail();
    if (detail) {
        *p++ = ';';
        *p++ = ' ';
        while (*detail && p < reason + sizeof(reason) - 1) *p++ = *detail++;
    }
    *p = 0;
    return reason;
}

static void report_hardware(void)
{
    const struct lk_hardware_info info = hardware;
    if (!info.cpu_status) {
        lk_puts("YukinoXNU: CPU cores (DSU)="); lk_putdec(info.cores);
        lk_puts(" PEs="); lk_putdec(info.pes);
        lk_puts("\n");
    } else lk_puts("YukinoXNU: CPU cores (hardware)=unknown\n");
    if (!info.dram_status) {
        lk_puts("YukinoXNU: physical RAM (EMI)="); lk_putdec(info.dram.bytes / (1024 * 1024));
        lk_puts(" MiB controllers="); lk_putdec(info.dram.controllers);
        lk_puts(" channels="); lk_putdec(info.dram.channels);
        lk_puts(" max_ranks="); lk_putdec(info.dram.ranks); lk_puts("\n");
    } else lk_puts("YukinoXNU: physical RAM (hardware)=unknown\n");
    lk_debug_event("hardware.cpu.status", (lk_u64)info.cpu_status);
    lk_debug_event("hardware.dram.status", (lk_u64)info.dram_status);
}

/* Bring-up breadcrumbs: a device may publish entry/early stages to persistent
 * memory before any other console exists. The generic build keeps them empty. */
__attribute__((weak)) void lk_platform_stage(lk_u32 index, const char *text)
{
    (void)index;
    (void)text;
}

__attribute__((weak)) void lk_platform_trace_line(const char *text)
{
    (void)text;
}

_Noreturn void lk_main(lk_u64 x0, lk_u64 x1, lk_u64 x2, lk_u64 x3,
                      lk_u64 exception_level, lk_u64 sctlr)
{
    lk_platform_stage(1, "main");
    lk_log_init();
    lk_platform_stage(2, "log_init");
    /* Before anything that can block: this number is the only evidence that
     * the sticky window survived the reset that ended the previous run. */
    (void)lk_platform_boot_cycle();
    /* Put the whole previous stage record into the loader log as well as on the
     * menu: a photograph of five hex rows can lose bytes at the screen edge or
     * under the hint band, while the log is exported intact (Advanced -> Logs
     * or the QR pages) and still carries the YXNU: prefix the pull script
     * greps for. */
    {
        const char *record = lk_platform_previous_stages_all();
        if (record && record[0]) {
            lk_puts("YXNU:prev ");
            lk_puts(record);
            lk_puts("\n");
        }
    }
    lk_puts("YukinoXNU Booted\n");
    lk_platform_stage(3, "first_puts");
    lk_cpu_enable_icache(exception_level);
    lk_platform_stage(4, "icache");
    counter_frequency = lk_cpu_counter_frequency();
    boot_ticks = lk_cpu_ticks();
    lk_platform_stage(5, "counter");
    /* Early: the loader's boot-image buffer is plain DRAM until the memory
     * plan claims it, and it answers whether a boot payload can replace the
     * UFS collection read. */
    lk_boot_image_scan();
    lk_puts("YukinoXNU: boot image ");
    if (lk_boot_image_base()) lk_puthex(lk_boot_image_base());
    else lk_puts("not-found");
    lk_puts(lk_boot_image_tail_seen() ? " tail=yes\n" : " tail=no\n");
    lk_puts("YukinoXNU: platform=" LK_SOC_VENDOR " name=" LK_SOC_NAME "\n");
    /* Printed, not only stored in pstore: after a flash the first question is
     * always "is this the image I just built?", and a stamp the eye can read
     * settles it without another round trip. */
    lk_puts("YukinoXNU: build " __DATE__ " " __TIME__ "\n");
    lk_debug_event("entry.el", exception_level);
    lk_boot_status.magic = 0x4c4b424f4f543031ULL;
    lk_boot_status.stage = LK_STAGE_ENTERED;
    lk_boot_status.args[0] = x0;
    lk_boot_status.args[1] = x1;
    lk_boot_status.args[2] = x2;
    lk_boot_status.args[3] = x3;
    lk_boot_status.exception_level = exception_level;
    lk_boot_status.sctlr = sctlr;
    lk_boot_status.image_base = (lk_uptr)__image_start;
    lk_boot_status.image_size = (lk_uptr)__image_end - (lk_uptr)__image_start;
    lk_cpu_log_info("entry");
    lk_hardware_probe(&hardware);
    lk_platform_stage(6, "hardware");
    lk_u64 smp_ticks = trace_phase(0, 0);
    lk_smp_boot(hardware.cpu_status ? 0 : hardware.pes, &smp_result);
    (void)trace_phase("boot.smp_us", smp_ticks);
    if (smp_result.requested && lk_smp_handoff(&smp_result, main_continue))
        lk_puts("YukinoXNU: main CPU handoff refused; keeping entry CPU\n");
    main_continue();
}

/* Weak defaults keep the generic loader buildable on platforms without a
 * stock Android payload.  The Pearl platform provides strong definitions;
 * the boot contract is documented in docs/lk-boot-menu.md. */
__attribute__((weak)) void lk_platform_android_notify(struct lk_fdt *tree)
{
    (void)tree;
}

__attribute__((weak)) int lk_platform_android_present(void)
{
    return 0;
}

/* Optional short diagnostic appended to the disabled Android subtitle. */
__attribute__((weak)) const char *lk_platform_android_detail(void)
{
    return 0;
}

__attribute__((weak)) _Noreturn void
lk_platform_android_boot(void *fdt, int recovery)
{
    (void)fdt;
    (void)recovery;
    lk_halt();
    for (;;) __asm__ volatile("wfe");
}

__attribute__((weak)) _Noreturn void lk_platform_power_off(void)
{
    lk_halt();
    for (;;) __asm__ volatile("wfe");
}

/* Leaving the loader without cutting power is what makes the persistent log
 * readable: a warm reset keeps ramoops, a power cycle does not. The platform
 * overrides this with its watchdog reset; a platform without one halts. */
__attribute__((weak)) lk_u32 lk_platform_boot_count(void)
{
    return 0;
}

__attribute__((weak)) int lk_platform_watchdog_pet(void)
{
    return -1;
}

__attribute__((weak)) int lk_platform_watchdog_disarm(void)
{
    return -1;
}

__attribute__((weak)) int lk_platform_watchdog_arm(void)
{
    return -1;
}

/* Platforms without a programmable window keep the compiled-in one. */
__attribute__((weak)) int lk_platform_watchdog_arm_seconds(unsigned seconds)
{
    (void)seconds;
    return lk_platform_watchdog_arm();
}

__attribute__((weak)) int lk_platform_display_last_present(void)
{
    return -1;
}

__attribute__((weak)) const char *lk_platform_previous_panic(void)
{
    return 0;
}

__attribute__((weak)) const char *lk_platform_previous_trace(void)
{
    return 0;
}

__attribute__((weak)) const char *lk_platform_previous_status(void)
{
    return 0;
}

__attribute__((weak)) const char *lk_platform_previous_stages(void)
{
    return 0;
}

__attribute__((weak)) int lk_platform_watchdog_words(lk_u32 *before, lk_u32 *after,
                                                     lk_u32 *status)
{
    if (before) *before = 0;
    if (after) *after = 0;
    if (status) *status = 0xffffffffU;
    return -1;
}

/* The armed window as the hardware actually holds it. A platform that cannot
 * say keeps the weak default, and the caller logs nothing. */
__attribute__((weak)) int lk_platform_watchdog_length(lk_u32 *raw)
{
    (void)raw;
    return -1;
}

__attribute__((weak)) int lk_platform_ufs_command_stats(lk_u32 *ocs, lk_u32 *scsi_status,
                                                        lk_u32 *retries, lk_u32 *doorbell_us)
{
    (void)ocs; (void)scsi_status; (void)retries; (void)doorbell_us;
    return -1;
}

__attribute__((weak)) void lk_platform_ufs_log_link(void)
{
}

__attribute__((weak)) _Noreturn void lk_platform_reboot(void)
{
    lk_halt();
    for (;;) __asm__ volatile("wfe");
}

/* A platform boot path writes to addresses the FDT never named, so the loader
 * that owns the memory plan has to answer whether the plan covers them. */
#ifdef LK_DIAGNOSTIC_USB
__attribute__((weak)) void lk_platform_usb_probe(void)
{
}
__attribute__((weak)) void lk_platform_usb_bringup(void)
{
}
#endif

__attribute__((weak)) int lk_platform_staging_reserve(struct lk_memory_range *ranges,
                                                       lk_u32 capacity)
{
    (void)ranges;
    (void)capacity;
    return -1;
}

/* True when [base, base + size) is real DRAM that nothing but this loader has
 * reserved. The chainload writes at compile-time addresses, so it cannot ask
 * the allocator for them; what it can prove is that no foreign owner sits
 * there. The window is declared reserved at plan time, so it is deliberately
 * outside every usable range - which is exactly why "is it usable" alone is
 * the wrong question for it. */
int lk_platform_range_owned(lk_u64 base, lk_u64 size)
{
    struct lk_memory_range range = {base, size};
    if (!size || lk_boot_status.memory_status || !staging_count) return 0;
    int inside = 0;
    for (lk_u32 i = 0; i < memory_map.bank_count; ++i)
        if (lk_memory_range_contains(&memory_map.banks[i], &range)) { inside = 1; break; }
    if (!inside) return 0;
    for (lk_u32 i = 0; i < memory_map.reserved_count; ++i) {
        lk_u64 end = base + size;
        lk_u64 stop = memory_map.reserved[i].base + memory_map.reserved[i].size;
        if (memory_map.reserved[i].base >= end || stop <= base) continue;
        int ours = 0;
        for (lk_u32 j = 0; j < staging_count; ++j)
            /* Either the reservation is our window, or finalization merged it
             * with the neighbouring block; both leave our bytes ours. */
            if (lk_memory_range_contains(&staging_windows[j], &memory_map.reserved[i]) ||
                lk_memory_range_contains(&memory_map.reserved[i], &staging_windows[j]))
                ours = 1;
        if (!ours) return 0;
    }
    return 1;
}

int lk_platform_range_usable(lk_u64 base, lk_u64 size)
{
    struct lk_memory_range range = {base, size};
    if (!size || lk_boot_status.memory_status) {
        lk_puts("YukinoXNU: range "); lk_puthex(base); lk_puts("+");
        lk_puthex(size); lk_puts(" refused: plan status=");
        lk_putdec((unsigned)(lk_boot_status.memory_status ? 1 : 0)); lk_puts("\n");
        return 0;
    }
    for (lk_u32 i = 0; i < memory_map.usable_count; ++i)
        if (lk_memory_range_contains(&memory_map.usable[i], &range)) return 1;
    /* A bare "not usable" costs a whole boot to localise. Name the intervals
     * that survive around the window and every reservation that cuts it; this
     * only runs after a refusal, never on the accepting path. */
    lk_puts("YukinoXNU: range "); lk_puthex(base); lk_puts("+");
    lk_puthex(size); lk_puts(" split");
    for (lk_u32 i = 0; i < memory_map.usable_count; ++i) {
        lk_u64 end = base + size;
        lk_u64 stop = memory_map.usable[i].base + memory_map.usable[i].size;
        if (memory_map.usable[i].base < end && stop > base) {
            lk_puts(" u="); lk_puthex(memory_map.usable[i].base);
            lk_puts("+"); lk_puthex(memory_map.usable[i].size);
        }
    }
    for (lk_u32 i = 0; i < memory_map.reserved_count; ++i) {
        lk_u64 end = base + size;
        lk_u64 stop = memory_map.reserved[i].base + memory_map.reserved[i].size;
        if (memory_map.reserved[i].base < end && stop > base) {
            lk_puts(" r="); lk_puthex(memory_map.reserved[i].base);
            lk_puts("+"); lk_puthex(memory_map.reserved[i].size);
        }
    }
    lk_puts("\n");
    return 0;
}

/* The log viewer owns the panel while it runs; on return the menu must
 * repaint everything, not just the rows, or it would draw over a black
 * screen. */
static void open_logs(void *context)
{
    struct lk_fb_console *console = context;
    lk_log_view_run(console);
    if (console) {
        console->dirty = 1;
        console->column = console->row = 0;
    }
}

static void open_advanced(void *context)
{
    struct lk_memu *menu = context;
    menu->page = 1;
    menu->entries = advanced_entries;
    menu->count = 5;
    menu->selected = 0;
}

static void close_advanced(void *context)
{
    struct lk_memu *menu = context;
    menu->page = 0;
    menu->entries = boot_entries;
    menu->count = 3;
    menu->selected = 1;
}

/* A kernel expects every non-boot CPU to be off. LK parks the workers it
 * started in its own code and data; once the kernel reclaims that RAM they
 * would run garbage, and its PSCI CPU_ON for them would fail with ALREADY_ON,
 * so they would never join the kernel. Power them down exactly like the XNU
 * path does, and refuse the boot if PSCI CPU_OFF cannot be confirmed. */
static int stop_secondaries_for_kernel(void)
{
    if (!smp_result.requested) return 0;
    int status = lk_smp_quiesce(&smp_result);
    if (status || !lk_smp_quiesced()) {
        lk_puts("YukinoXNU: Android SMP quiesce failed status=");
        lk_puthex((lk_u64)status);
        lk_puts("\n");
        return -1;
    }
    lk_puts("YukinoXNU: Android secondaries powered off\n");
    return 0;
}

lk_u64 lk_boot_uptime_ms(void)
{
    if (!counter_frequency) return 0;
    return lk_cpu_ticks_to_us(lk_cpu_ticks() - boot_ticks, counter_frequency) / 1000U;
}

/* Boot image discovery. The stock loader reads boot_a into RAM before it
 * decompresses the kernel slot, but no argument says where that buffer lives,
 * so scan the DRAM window the MTK loaders use. A hit is only trusted together
 * with the marker pack_v4 writes into the spare tail: an old image from a
 * previous boot could sit anywhere, but its tail would not match. */
#define LK_BOOT_IMAGE_SCAN_BASE 0x40000000ULL
#define LK_BOOT_IMAGE_SCAN_END  0x60000000ULL
#define LK_BOOT_IMAGE_SCAN_STEP 0x10000ULL
/* 64 MiB partition - 4 KiB, the offset pack_v4 stamps with the marker. */
#define LK_BOOT_IMAGE_MARKER_OFF 0x03fff000ULL

static lk_u64 boot_image_base;
static int boot_image_tail;

lk_u64 lk_boot_image_base(void) { return boot_image_base; }
int lk_boot_image_tail_seen(void) { return boot_image_tail; }

static int magic32(lk_u64 address, lk_u32 lo, lk_u32 hi)
{
    lk_u32 a = 0, b = 0;
    if (lk_probe_read32((const volatile lk_u32 *)(lk_uptr)address, &a)) return -1;
    if (lk_probe_read32((const volatile lk_u32 *)(lk_uptr)(address + 4), &b)) return -1;
    return a == lo && b == hi;
}

void lk_boot_image_scan(void)
{
    const lk_u32 tag_lo = 'A' | ('N' << 8) | ('D' << 16) | ('R' << 24);
    const lk_u32 tag_hi = 'O' | ('I' << 8) | ('D' << 16) | ('!' << 24);
    const lk_u32 mark_lo = 'Y' | ('K' << 8) | ('B' << 16) | ('O' << 24);
    const lk_u32 mark_hi = 'O' | ('T' << 8) | ('0' << 16) | ('1' << 24);
    lk_u64 first = 0;
    for (lk_u64 at = LK_BOOT_IMAGE_SCAN_BASE; at < LK_BOOT_IMAGE_SCAN_END;
         at += LK_BOOT_IMAGE_SCAN_STEP) {
        if (magic32(at, tag_lo, tag_hi) != 1) continue;
        if (!first) first = at;
        if (magic32(at + LK_BOOT_IMAGE_MARKER_OFF, mark_lo, mark_hi) == 1) {
            boot_image_base = at;
            boot_image_tail = 1;
            return;
        }
    }
    /* No tail anywhere: report the first image header so the address is still
     * known, but the tail answer stays "no". */
    boot_image_base = first;
}

static _Noreturn void boot_android(void *context)
{
    if (stop_secondaries_for_kernel()) {
        lk_puts("YukinoXNU: Android boot refused; secondaries still running\n");
        lk_halt();
    }
    lk_platform_android_boot(context, 0);
}

static _Noreturn void boot_recovery(void *context)
{
    if (stop_secondaries_for_kernel()) {
        lk_puts("YukinoXNU: Recovery boot refused; secondaries still running\n");
        lk_halt();
    }
    lk_platform_android_boot(context, 1);
}

static _Noreturn void power_off(void *context)
{
    (void)context;
    lk_platform_power_off();
}

static _Noreturn void reboot_device(void *context)
{
    (void)context;
    lk_puts("YukinoXNU: rebooting to keep the persistent log readable\n");
    lk_platform_reboot();
}

/* Read the payload, derive the boot arguments and prepare XNU.
 *
 * This is the part that touches storage: the collection sits at the first
 * megabyte of the root partition, so the UFS controller is started here and
 * only here. Runs from the iOS menu entry, after the choice was made, which
 * keeps the Android path exactly as the stock loader left it. */
static void xnu_prepare_now(void)
{
    lk_boot_status.stage = LK_STAGE_PREPARING_XNU;
    if (lk_boot_status.memory_status) {
        xnu_boot = (struct lk_xnu_boot){.status = LK_XNU_NO_MEMORY,
            .unavailable = "Boot memory ownership unavailable"};
    } else {
        struct lk_memory_range initrd = {lk_boot_status.initrd_start,
            lk_boot_status.initrd_end - lk_boot_status.initrd_start};
        /* Order matters: a prelinked collection never fits an image front, so
         * it travels in the boot partition's spare tail and is tried FIRST.
         * The embedded payload is the fallback (today's kernel), then the
         * stock initrd. The old order asked for the collection only when no
         * payload was embedded, which is never true for a --xnu-bundle image,
         * so the collection was never read at all. */
        struct lk_memory_range source = lk_xnu_collection_payload(&memory_map);
        int embedded = 0;
        if (source.size) {
            lk_xnu_payload_source = LK_XNU_SOURCE_COLLECTION;
        } else {
            source = lk_xnu_embedded_payload();
            embedded = source.size != 0;
            lk_xnu_payload_source = embedded ? LK_XNU_SOURCE_EMBEDDED : LK_XNU_SOURCE_INITRD;
        }
        if (!source.size) source = initrd;
        /* The XNU container may be gzip-compressed, either as the packed
         * initrd or as the embedded .xnu_payload section. ISIZE in the trailer
         * states the byte count before any decode work; the inflated copy
         * lands in a claimed window inside the cached decode map, so it passes
         * the reserved-RAM checks below like any other payload. A failed
         * inflate leaves the payload empty, which the prepare step then
         * reports as missing.
         *
         * Compressing the embedded copy is what lets one image carry both the
         * Android Image and XNU: the Mach-O shrinks from 11.2 MiB to 4.3 MiB,
         * and the loader's kernel slot stays below the sizes this bootloader
         * has already been proven to accept. */
        if (source.size >= 18) {
            const unsigned char *stream =
                (const unsigned char *)(lk_uptr)source.base;
            if (stream[0] == 0x1f && stream[1] == 0x8b && stream[2] == 8) {
                lk_u64 isize = (lk_u64)stream[source.size - 4] |
                    (lk_u64)stream[source.size - 3] << 8 |
                    (lk_u64)stream[source.size - 2] << 16 |
                    (lk_u64)stream[source.size - 1] << 24;
                lk_u64 claim = (isize + 0xffffULL) & ~0xffffULL;
                const lk_u64 window_end = LK_DECODE_WINDOW_BASE +
                    (lk_u64)LK_DECODE_WINDOW_MAX_BLOCKS * 0x200000ULL;
                lk_u64 base = 0;
                int failed = 1;
                if (isize && claim <= LK_XNU_MAX_IMAGE + LK_XNU_MAX_RAMDISK + 4096 &&
                    !lk_memory_find(&memory_map, claim, 0x1000,
                                    LK_DECODE_WINDOW_BASE, window_end, &base) &&
                    base + claim <= window_end &&
                    !lk_memory_claim(&memory_map,
                        (struct lk_memory_range){base, claim})) {
                    unsigned blocks = (unsigned)
                        ((base + claim - LK_DECODE_WINDOW_BASE + 0x1fffffULL) >> 21);
                    if (blocks > LK_DECODE_WINDOW_MAX_BLOCKS)
                        blocks = LK_DECODE_WINDOW_MAX_BLOCKS;
                    lk_puts("YukinoXNU: XNU inflating compressed=");
                    lk_putdec(source.size);
                    lk_puts(" bytes=");
                    lk_putdec(isize);
                    lk_puts("\n");
                    lk_u64 produced = 0;
                    lk_decode_window_on(blocks);
                    int error = lk_gzip_inflate(stream, source.size,
                        (void *)(lk_uptr)base, isize, &produced);
                    lk_decode_window_off();
                    if (!error && produced == isize) {
                        source = (struct lk_memory_range){base, isize};
                        lk_puts("YukinoXNU: XNU source=inflated bytes=");
                        lk_putdec(produced);
                        lk_puts("\n");
                        failed = 0;
                    }
                }
                if (failed) {
                    lk_puts("YukinoXNU: XNU payload inflate failed\n");
                    source = (struct lk_memory_range){0, 0};
                }
            }
        }
        lk_puts(embedded ? "YukinoXNU: XNU source=embedded bytes=" : "YukinoXNU: XNU source=initrd bytes=");
        lk_putdec(source.size); lk_puts("\n");
#ifdef LK_DEBUG
        lk_puts("YukinoXNU: bootloader initrd bytes="); lk_putdec(initrd.size);
        /* Only inspect an eight-byte prefix inside an actual RAM bank.
         * This is format evidence, never an unbounded dump or a magic scan. */
        for (lk_u32 i = 0; i < memory_map.bank_count && initrd.size >= 8; ++i) {
            if (!lk_memory_range_contains(&memory_map.banks[i], &initrd)) continue;
            lk_u32 low, high;
            if (!lk_probe_read32((const volatile lk_u32 *)(lk_uptr)initrd.base, &low) &&
                !lk_probe_read32((const volatile lk_u32 *)(lk_uptr)(initrd.base + 4), &high)) {
                lk_puts(" head_le="); lk_puthex(((lk_u64)high << 32) | low);
            }
            break;
        }
        lk_puts("\n");
#endif
        /* 12377 asks for 4 * SHA512 = 256 bytes of bootloader entropy; a
         * 64-byte property makes PE_get_random_seed() panic on the first
         * early_random() call inside arm_vm_init. */
        unsigned char seed[LK_XNU_RANDOM_SEED_SIZE];
        int seed_status = source.size ? lk_entropy_fill(seed, sizeof(seed)) : -1;
        /* Physical RAM inventory: the EMI decode is the preferred source, but
         * a platform that has not published a verified EMI layout must not
         * make the handoff impossible. The FDT memory nodes are the
         * bootloader's own description of installed RAM, so their total is a
         * definition, not a guess; it is reported separately so a wrong value
         * is visible in the log instead of silent. */
        lk_u64 actual_ram = hardware.dram_status ? 0 : hardware.dram.bytes;
        if (!actual_ram) {
            lk_u64 total = 0;
            for (lk_u32 i = 0; i < memory_map.bank_count; ++i)
                total += memory_map.banks[i].size;
            if (total) {
                actual_ram = total;
                lk_puts("YukinoXNU: RAM from FDT=");
                lk_putdec(total / (1024 * 1024));
                lk_puts(" MiB\n");
                lk_debug_event("hardware.dram.fdt", total);
            }
        }
#if defined(LK_XNU_BOOTSTRAP) && defined(LK_DEBUG)
        const struct lk_xnu_trace_config trace = {
            .callback = (lk_uptr)xnu_early_trace,
            .code = {(lk_uptr)__image_start, (lk_uptr)__core_end - (lk_uptr)__image_start},
            .framebuffer = {framebuffer_console.framebuffer.base, framebuffer_console.framebuffer.size},
        };
#endif
        const struct lk_xnu_environment env = {
            .actual_ram = actual_ram,
#ifdef LK_XNU_ROOT_PARTITION
            .root_partition=LK_XNU_ROOT_PARTITION,
#endif
#ifdef LK_DISPLAY_DPI
            .display_dpi=LK_DISPLAY_DPI,
#endif
            .boot_affinity = lk_xnu_arch_affinity(), .smp = &smp_result,
            .counter_frequency = counter_frequency, .tree = &boot_tree,
            .random_seed = seed_status ? 0 : seed,
            .framebuffer = lk_boot_status.framebuffer_status == 1 ? &framebuffer_console.framebuffer : 0,
#if defined(LK_XNU_BOOTSTRAP) && defined(LK_DEBUG)
            .trace = &trace,
#endif
        };
        lk_xnu_prepare(&memory_map, source, &env, &xnu_boot);
        lk_entropy_clear_bytes(seed, sizeof(seed));
        /* The console ring is rewritten by the next boot, and booting Android
         * replaces the pstore console outright. The verdict therefore goes
         * into a sticky slot: "why did XNU refuse" must survive the very boot
         * that proves Android works. */
        {
            char verdict[200];
            lk_u32 at = 0;
            const char *head = "xnu status=";
            for (lk_u32 i = 0; head[i] && at + 2 < sizeof(verdict); ++i) verdict[at++] = head[i];
            int status = xnu_boot.status;
            if (status < 0) { verdict[at++] = '-'; status = -status; }
            char digits[12];
            lk_u32 count = 0;
            if (!status) digits[count++] = '0';
            while (status > 0 && count < sizeof(digits)) {
                digits[count++] = (char)('0' + status % 10);
                status /= 10;
            }
            while (count) verdict[at++] = digits[--count];
            verdict[at++] = ' ';
            const char *reason = xnu_boot.unavailable ? xnu_boot.unavailable : "ready";
            for (lk_u32 i = 0; reason[i] && at + 1 < sizeof(verdict); ++i) verdict[at++] = reason[i];
            verdict[at] = 0;
            lk_platform_note_long(25, verdict);
        }
    }
}

/* The menu entry: prepare first, then hand off. Both the collection read and
 * the preparation live behind this call, so nothing above the menu touches
 * UFS. */
static _Noreturn void xnu_boot_selected(void *context)
{
    (void)context;
    xnu_prepare_now();
    lk_xnu_enter(&xnu_boot);
}

static _Noreturn void main_continue(void)
{
    lk_u64 exception_level = lk_boot_status.exception_level;
    lk_u64 runtime_sctlr = lk_cpu_enable_icache(exception_level);
    lk_cpu_log_info("main");
    /* Discover exclusions before allocating any XNU RAM. */
    inspect_fdt(lk_boot_status.args[0]);
    /* Why this boot started is the one fact the previous run cannot leave
     * anywhere durable: the DRAM slots are re-initialised by the reset, so the
     * bootloader's own record is the only surviving account. The bootconfig
     * tail behind the initrd carries it as androidboot.bootreason. Capture it
     * before anything else reuses that memory; the menu and the disk log both
     * print it, and "wdt" there would settle what the reset actually was. */
    {
        char why[24];
        if (!lk_bootconfig_get(lk_boot_status.initrd_end, "androidboot.bootreason",
                               why, sizeof(why))) {
            lk_bootconfig_note_reason(why);
            lk_puts("YukinoXNU: boot reason=");
            lk_puts(why);
            lk_puts("\n");
        } else {
            lk_puts("YukinoXNU: boot reason=? (no bootconfig tail)\n");
        }
    }
    /* Console ownership and first paint precede optional CPU reporting. */
    lk_puts(exception_level == 2 ? "YukinoXNU: entered at EL2\n" : "YukinoXNU: entered at EL1\n");
    lk_puts((runtime_sctlr & (1U << 12)) ? "YukinoXNU: cache I=on" : "YukinoXNU: cache I=off");
    lk_puts((runtime_sctlr & 4) ? " D=on" : " D=off");
    lk_puts((runtime_sctlr & 1) ? " MMU=on\n" : " MMU=off\n");
    lk_debug_event("cpu.runtime_sctlr", runtime_sctlr);
    report_hardware();
#ifdef LK_DIAGNOSTIC_USB
    /* Before anything claims memory or touches a clock: what the bootloader
     * left in the USB controller is the evidence the next step depends on.
     * The bring-up follows immediately: on this board the bootloader hands
     * over a powered-down port, so "just read it" and "just power it" are one
     * experiment, and one flash. */
    lk_platform_usb_probe();
    lk_platform_usb_bringup();
#endif
    if (smp_result.requested) lk_smp_report(&smp_result);
#ifdef LK_PLATFORM_SECURE_RNG
    struct lk_secure_rng_config firmware_rng;
    if (lk_platform_secure_rng_config(&boot_tree, &firmware_rng) ||
        lk_secure_rng_configure(&firmware_rng))
        lk_puts("YukinoXNU: firmware entropy unavailable\n");
#endif
#ifdef LK_DIAGNOSTIC_RNG
    struct lk_secure_rng_config rng_cfg;
    struct lk_secure_rng_report rng_result;
    lk_puts("YukinoXNU: firmware RNG probe starting\n");
    if (lk_platform_secure_rng_config(&boot_tree, &rng_cfg)) {
        lk_puts("YukinoXNU: firmware RNG probe REFUSED: FDT protocol mismatch\n");
    } else {
        int rng_status = lk_secure_rng_probe(&rng_cfg, &rng_result);
        lk_puts(rng_status ? "YukinoXNU: firmware RNG probe FAIL stage=" : "YukinoXNU: firmware RNG probe PASS stage=");
        lk_putdec(rng_result.stage); lk_puts(" bytes="); lk_putdec(rng_result.bytes);
        lk_puts(" calls="); lk_putdec(rng_result.calls);
        if (rng_result.error) { lk_puts(" status="); lk_puthex(rng_result.error); }
        lk_puts("\n");
    }
#endif
#ifdef LK_DIAGNOSTIC_IRQ
    struct lk_xnu_profile irq_profile = {0};
    struct lk_xnu_io irq_io;
    struct lk_gic_test irq_result;
    lk_platform_xnu_profile(&irq_profile);
    lk_puts("YukinoXNU: Group1 virtual timer IRQ test starting\n");
    if (!irq_profile.resources || irq_profile.resources(&boot_tree, &irq_io)) {
        lk_puts("YukinoXNU: IRQ test refused: platform resources unavailable\n");
    } else {
        int irq_status = lk_gic_timer_test(irq_io.gicd, irq_io.gicr, LK_VIRTUAL_TIMER_IRQ, &irq_result);
        lk_puts(irq_status == -2 ? "YukinoXNU: IRQ test REFUSED stage=" :
                irq_status ? "YukinoXNU: IRQ test FAIL stage=" : "YukinoXNU: IRQ test PASS stage=");
        lk_putdec(irq_result.stage); lk_puts(" intid="); lk_putdec(irq_result.intid);
        lk_puts(" gicr="); lk_puthex(irq_result.redistributor);
        lk_puts(" elapsed_us="); lk_putdec(irq_result.elapsed_us);
        lk_puts(" counter_hz="); lk_putdec(irq_result.frequency);
        lk_puts(" gicd_ctlr="); lk_puthex(irq_result.distributor); lk_puts("\n");
        if (irq_status) {
            lk_puts("YukinoXNU: IRQ detail="); lk_putdec(irq_result.detail);
            lk_puts(" group="); lk_puthex(irq_result.group);
            lk_puts(" priority="); lk_puthex(irq_result.priority);
            lk_puts(" config="); lk_puthex(irq_result.config);
            lk_puts(" enabled="); lk_puthex(irq_result.enabled);
            lk_puts(" pmr="); lk_puthex(irq_result.pmr); lk_puts("\n");
        }
        unsigned char irq_seed[LK_ENTROPY_SEED_SIZE];
        lk_u64 granules;
        __asm__ volatile("mrs %0, id_aa64mmfr0_el1" : "=r"(granules));
        lk_puts("YukinoXNU: XNU preflight MMFR0="); lk_puthex(granules);
        lk_puts(lk_entropy_seed(irq_seed) ? " hardware_entropy=unavailable\n" : " hardware_entropy=ready\n");
        lk_entropy_clear(irq_seed);
    }
#endif
    /* Menu availability only. The collection lives on the root partition, and
     * reading it here started the storage controller for every boot — the
     * Android path included, which then could not take the controller over
     * (2026-12-12, v74: Android stuck at boot). Asking for the embedded
     * payload is linker-owned RAM and touches no storage; the real selection
     * happens in xnu_boot_selected() after the user picks iOS. */
    xnu_boot = (struct lk_xnu_boot){0};
    lk_boot_status.candidate_base = 0;
    lk_boot_status.candidate_size = 0;
    lk_boot_status.usable_bytes = memory_map.total_usable;
    lk_boot_status.reserved_ranges = memory_map.reserved_count;
    lk_boot_status.candidate_base = xnu_boot.physical_base;
    lk_boot_status.candidate_size = xnu_boot.size;
    lk_boot_status.usable_bytes = memory_map.total_usable;
    lk_boot_status.reserved_ranges = memory_map.reserved_count;
    lk_debug_event("xnu.prepare.status", (lk_u64)xnu_boot.status);
#ifdef LK_DIAGNOSTIC_DISPLAY
    if (native_present_needed) {
        lk_simplefb_flush(&framebuffer_console);
        lk_debug_event("display.console.frames", console_frames);
    }
#endif
    if ((lk_boot_status.framebuffer_status == 1 || lk_boot_status.framebuffer_status == 4) && counter_frequency) {
        /* Snapshot before reporting: these extra output lines are not included. */
        struct lk_fb_stats stats = framebuffer_console.stats;
        lk_u64 elapsed = lk_cpu_ticks_to_us(lk_cpu_ticks() - boot_ticks, counter_frequency);
        lk_puts("YukinoXNU: console us: draw="); lk_putdec(lk_cpu_ticks_to_us(stats.render_ticks, counter_frequency));
        lk_puts(" clear="); lk_putdec(lk_cpu_ticks_to_us(stats.clear_ticks, counter_frequency));
        lk_puts(" scroll="); lk_putdec(lk_cpu_ticks_to_us(stats.scroll_ticks, counter_frequency));
        lk_puts(" present="); lk_putdec(lk_cpu_ticks_to_us(stats.present_ticks, counter_frequency));
        lk_puts("\nYukinoXNU: console submits="); lk_putdec(stats.present_calls);
        lk_puts(" first_frame_us=");
        if (first_frame_us) lk_putdec(first_frame_us); else lk_puts("unobserved");
        lk_puts(" startup_us="); lk_putdec(elapsed); lk_puts("\n");
        lk_debug_event("console.counter_hz", counter_frequency);
    }
#ifdef LK_DEBUG
    int pstore_status = lk_pstore_console_check(lk_log_record.text, lk_log_record.length);
    lk_debug_event("pstore.readback.status", (lk_u64)pstore_status);
    /* Redundant recovery frames are for corruption/faults, not every boot. */
    if (pstore_status == -2) lk_log_debug_snapshot();
#endif
    int android_present = lk_platform_android_present();
    const char *android_unavailable = android_present ? 0 : android_reason_string();
    boot_entries[0] = (struct lk_memu_entry){.name = "Android",
        .unavailable = android_unavailable,
        .kernel_present = android_present,
        .boot = boot_android, .context = &boot_tree};
    boot_entries[1] = (struct lk_memu_entry){.name = "iOS",
        .unavailable = 0,
        .kernel_present = lk_xnu_embedded_payload().size != 0,
        .boot = xnu_boot_selected, .context = 0};
    boot_entries[2] = (struct lk_memu_entry){.name = "Advanced",
        .action = open_advanced, .context = &boot_menu};
    advanced_entries[0] = (struct lk_memu_entry){.name = "Android",
        .unavailable = android_unavailable,
        .kernel_present = android_present,
        .boot = boot_android, .context = &boot_tree};
    advanced_entries[1] = (struct lk_memu_entry){.name = "Recovery",
        .unavailable = android_unavailable,
        .kernel_present = android_present,
        .boot = boot_recovery, .context = &boot_tree};
    advanced_entries[2] = (struct lk_memu_entry){.name = "Reboot",
        .boot = reboot_device};
    advanced_entries[3] = (struct lk_memu_entry){.name = "Power off",
        .boot = power_off};
    advanced_entries[4] = (struct lk_memu_entry){.name = "Logs",
        .action = open_logs, .context = &framebuffer_console};
    advanced_entries[5] = (struct lk_memu_entry){.name = "Back",
        .action = close_advanced, .context = &boot_menu};
    if (lk_memu_open(&boot_menu, boot_entries, 3)) lk_halt();
    boot_menu.selected = 1;
#ifdef LK_MEMU_MIUIX
    if (framebuffer_console.pixels) {
        boot_menu.render = render_miuix;
        boot_menu.render_context = &framebuffer_console;
        boot_menu.idle = render_idle;
        boot_menu.idle_context = &framebuffer_console;
    }
#endif
    lk_boot_status.stage = LK_STAGE_MENU;
    lk_debug_event("menu.stage", lk_boot_status.stage);
    lk_memu_run(&boot_menu);
}
