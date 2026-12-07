#include <lk/xnu_trace.h>
#include <lk/endian.h>
#include <lk/memory.h>

_Static_assert(LK_XNU_TRACE_SIZE == LK_XNU_TRACE_HEADER + LK_XNU_TRACE_MAX * 16, "trace layout");
static void put64(unsigned char *p, lk_u64 v)
{
    for (unsigned i = 0; i < 8; ++i) p[i] = (unsigned char)(v >> (i * 8));
}
int lk_xnu_trace_build(void *output, const struct lk_xnu_trace_config *c,
                        const struct lk_memory_map *map, struct lk_memory_range kernel, lk_u64 stack)
{
    if (!output) return -1;
    unsigned char data[LK_XNU_TRACE_SIZE] = {0};
    memset(output, 0, sizeof(data));
    if (!c || !map || c->physical_only<0 || c->physical_only>1 ||
        c->framebuffer_ram<0 || c->framebuffer_ram>1 ||
        (c->physical_only && c->framebuffer_ram) ||
        !c->callback || (c->callback & 3) || (stack & 15) || stack < 16384 ||
        map->bank_count > LK_MEMORY_MAX_BANKS || map->reserved_count > LK_MEMORY_MAX_RESERVED ||
        !kernel.size || kernel.size > ~(lk_u64)0 - kernel.base ||
        !lk_memory_range_contains(&c->code, &(struct lk_memory_range){c->callback, 4}) ||
        !lk_memory_range_contains(&kernel, &(struct lk_memory_range){stack - 16384, 16384})) return -1;
    int stack_owned = 0;
    for (lk_u32 i = 0; i < map->reserved_count; ++i)
        if (lk_memory_range_contains(&map->reserved[i], &(struct lk_memory_range){stack-16384,16384})) stack_owned=1;
    if (!stack_owned) return -1;
    struct lk_memory_range aperture=kernel;
    if(c->framebuffer_ram){
        aperture=c->aperture;
        if(!lk_memory_range_contains(&aperture,&kernel) ||
           !lk_memory_range_contains(&aperture,&c->framebuffer))return -1;
    }
    /* Four slots, not three: on this board the panel canvas starts at
     * 0xfd72f000 and is 14 MiB tall, so it straddles the 0xfe000000 block
     * boundary. A range that cannot be contained in one bootstrap block used to
     * fail the whole build, the caller fell back to physical-only tracing, and
     * every post-MMU mark vanished without a word. Split it instead. */
    const lk_u64 block_mask = LK_XNU_TRACE_BLOCK - 1;
    struct lk_memory_range ranges[LK_XNU_TRACE_MAX];
    lk_u32 roles[LK_XNU_TRACE_MAX];
    unsigned count = 0;
    ranges[count] = c->code; roles[count] = 0; ++count;
    lk_u64 fb_base = c->framebuffer.base;
    lk_u64 fb_end = c->framebuffer.base + c->framebuffer.size;
    lk_u64 fb_block = fb_base & ~block_mask;
    lk_u64 first_end = fb_block + LK_XNU_TRACE_BLOCK;
    ranges[count] = (struct lk_memory_range){fb_block, (fb_end < first_end ? fb_end : first_end) - fb_block};
    roles[count] = 1; ++count;
    if (fb_end > first_end) {
        if (count == LK_XNU_TRACE_MAX) return -1;
        ranges[count] = (struct lk_memory_range){first_end, fb_end - first_end};
        roles[count] = 1; ++count;
    }
    if (count == LK_XNU_TRACE_MAX) return -1;
    ranges[count] = c->io; roles[count] = 2; ++count;

    /* The framebuffer may reuse an existing RAM TTE only while it really is
     * inside the sparse aperture this build describes. It is not on this board
     * (the canvas sits at 4.2 GiB, the aperture ends near 2.8 GiB), so insist
     * on that condition rather than failing the whole build. */
    int reuse_ram = c->framebuffer_ram && !c->physical_only &&
                    lk_memory_range_contains(&aperture, &c->framebuffer);
    lk_u64 blocks[LK_XNU_TRACE_MAX];
    for (unsigned n = 0; n < count; ++n) {
        blocks[n] = ranges[n].base & ~block_mask;
        struct lk_memory_range block = {blocks[n], LK_XNU_TRACE_BLOCK};
        if (!ranges[n].base || !lk_memory_range_contains(&block, &ranges[n]) ||
            (!c->physical_only && !(reuse_ram && roles[n] == 1) &&
             blocks[n] < aperture.base + aperture.size &&
             aperture.base < blocks[n] + LK_XNU_TRACE_BLOCK) ||
            (c->physical_only && ranges[n].base < kernel.base + kernel.size &&
             kernel.base < ranges[n].base + ranges[n].size) ||
            (reuse_ram && ranges[n].base < kernel.base + kernel.size &&
             kernel.base < ranges[n].base + ranges[n].size)) return -1;
        for (unsigned i = 0; i < n; ++i) if (blocks[i] == blocks[n]) return -1;
        if (roles[n] < 2) {
            int ram = 0, reserved = 0;
            for (lk_u32 i = 0; i < map->bank_count; ++i)
                if (lk_memory_range_contains(&map->banks[i], &ranges[n])) ram = 1;
            for (lk_u32 i = 0; i < map->reserved_count; ++i)
                if (lk_memory_range_contains(&map->reserved[i], &ranges[n])) reserved = 1;
            if (!ram || !reserved) return -1;
        }
        put64(data + LK_XNU_TRACE_HEADER + n * 16, blocks[n]);
        put64(data + LK_XNU_TRACE_HEADER + n * 16 + 8,
              reuse_ram && roles[n] == 1 ? 3 : roles[n]);
    }
    put64(data, LK_XNU_TRACE_MAGIC); put64(data + 8, c->callback);
    put64(data + 16, stack); put64(data + 32, count);
    /* Physical-only tracing is retired before the MMU; mapped tracing is the
     * opposite: it exists to survive the transition, so it is announced here
     * and the kernel keeps the callback instead of clearing it. */
    if(c->physical_only){put64(data+24,LK_XNU_TRACE_PHYSICAL);put64(data+32,0);}
    else put64(data+24,LK_XNU_TRACE_MAPPED);
    memcpy(output, data, sizeof(data));
    return 0;
}
