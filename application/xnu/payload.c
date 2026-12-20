#include <lk/xnu_payload.h>
#include <lk/xnu_abi.h>
#include <lk/xnu.h>
#include <lk/endian.h>
#include <lk/memory.h>

static int part(lk_u64 offset, lk_u64 size, lk_u64 limit)
{
    return offset >= LK_XNU_PAYLOAD_HEADER && !(offset & 15) && offset <= limit && size <= limit - offset;
}

static int trustcache_valid(const unsigned char *data, lk_u64 size)
{
    if (size < 8 || size > LK_XNU_MAX_TRUSTCACHE) return 0;
    lk_u32 count = lk_read_le32(data);
    if (!count || count > 16) return 0;
    lk_u64 header = 4 + (lk_u64)count * 4;
    if (size < header + 24) return 0;
    for (lk_u32 i = 0; i < count; ++i) {
        lk_u32 offset = lk_read_le32(data + 4 + i * 4);
        if (offset < header || offset > size - 24) return 0;
        if (lk_read_le32(data + offset) != 2) return 0;
    }
    return 1;
}

int lk_xnu_payload_open(const void *data, lk_u64 size, struct lk_xnu_payload *payload)
{
    if (!payload) return LK_XNU_INVALID;
    memset(payload, 0, sizeof(*payload));
    if (!data || size < 4 ||
        size > LK_XNU_MAX_IMAGE + LK_XNU_MAX_RAMDISK + LK_XNU_MAX_TRUSTCACHE + 4096)
        return LK_XNU_INVALID;
    const unsigned char *p = data;
    if (lk_read_le32(p) == 0xfeedfacf) {
        if (size > LK_XNU_MAX_IMAGE) return LK_XNU_INVALID;
        *payload = (struct lk_xnu_payload){.kernel = data, .kernel_size = size,
                                         .command_line = "-v keepsyms=1"};
        return 0;
    }
    static const unsigned char magic[] = "YUKXNU01";
    if (size < LK_XNU_PAYLOAD_HEADER) return LK_XNU_UNSUPPORTED;
    for (lk_u32 i = 0; i < 8; ++i) if (p[i] != magic[i]) return LK_XNU_UNSUPPORTED;
    if (lk_read_le32(p + 8) != 1 || lk_read_le32(p + 12) != LK_XNU_PAYLOAD_HEADER ||
        lk_read_le64(p + 16) != size || lk_read_le64(p + 88))
        return LK_XNU_UNSUPPORTED;
    lk_u64 offsets[4] = {lk_read_le64(p + 24), lk_read_le64(p + 40), lk_read_le64(p + 56),
                         lk_read_le64(p + 72)};
    lk_u64 sizes[4] = {lk_read_le64(p + 32), lk_read_le64(p + 48), lk_read_le64(p + 64),
                       lk_read_le64(p + 80)};
    if (sizes[0] < 32 || sizes[0] > LK_XNU_MAX_IMAGE || sizes[1] > LK_XNU_MAX_RAMDISK ||
        !sizes[2] || sizes[2] > LK_XNU_COMMAND_LINE_SIZE ||
        sizes[3] > LK_XNU_MAX_TRUSTCACHE || (!sizes[1] && offsets[1]) ||
        (!sizes[3] && offsets[3])) return LK_XNU_INVALID;
    for (lk_u32 i = 0; i < 4; ++i) {
        if (!sizes[i]) continue;
        if (!part(offsets[i], sizes[i], size)) return LK_XNU_INVALID;
        for (lk_u32 j = 0; j < i; ++j)
            if (sizes[j] && offsets[i] < offsets[j] + sizes[j] && offsets[j] < offsets[i] + sizes[i])
                return LK_XNU_INVALID;
    }
    if (sizes[3] && !trustcache_valid(p + offsets[3], sizes[3])) return LK_XNU_INVALID;
    const char *command = (const char *)p + offsets[2];
    if (command[sizes[2] - 1]) return LK_XNU_INVALID;
    for (lk_u64 i = 0; i + 1 < sizes[2]; ++i)
        if ((unsigned char)command[i] < 32 || (unsigned char)command[i] > 126) return LK_XNU_INVALID;
    payload->kernel = p + offsets[0];
    payload->ramdisk = sizes[1] ? p + offsets[1] : 0;
    payload->trustcache = sizes[3] ? p + offsets[3] : 0;
    payload->kernel_size = sizes[0];
    payload->ramdisk_size = sizes[1];
    payload->trustcache_size = sizes[3];
    payload->command_line = command;
    return 0;
}
