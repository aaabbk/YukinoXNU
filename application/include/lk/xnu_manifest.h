/* SPDX-License-Identifier: MIT
 * SHNGROOT v1 —— iOS 根镜像的 manifest 解析（YukinoXNU 共用件）
 *
 * 盘上形状（与 work/ios-image/build-userdata.py 生成的一致）：
 *   分区首块起 1 MiB 是 manifest 区，前 4096 字节是页：
 *     0..7    "SHNGROOT"
 *     8..11   version = 1            (u32 LE)
 *     12..15  window count           (u32 LE, 1..127)
 *     16..23  image_bytes            (u64 LE)
 *     24..    条目表，每条 128 字节：
 *               0..31   名字（NUL 结尾的 ASCII）
 *               32..39  offset   (u64 LE, 分区内字节偏移, 4096 对齐)
 *               40..47  size     (u64 LE, 4096 对齐)
 *               48..51  block_size (u32 LE, 512)
 *               52..55  flags    (u32 LE, bit0=只读窗口, bit1=可写窗口)
 *               56..87  sha256(窗口内容)
 *               88..127 保留
 *     4064..4095  sha256(页的前 4064 字节)
 *
 * 这份头只做“是不是一份能用的 manifest、窗口在哪”的判断，不碰任何 IO；
 * 内核用它在 GPT 分区里定位 OS/SystemOS 窗口，主机单测用同一份代码。
 */
#ifndef LK_XNU_MANIFEST_H
#define LK_XNU_MANIFEST_H

#define LK_XNU_MANIFEST_MAGIC "SHNGROOT"
#define LK_XNU_MANIFEST_PAGE  4096U
#define LK_XNU_ENTRY_BYTES    128U
#define LK_XNU_ENTRY_FIRST    24U
#define LK_XNU_SELF_HASH_AT   4064U
#define LK_XNU_WINDOWS_MAX    8U

/* 错误码（负数），便于日志里直接打 status= */
#define LK_XNU_MANIFEST_OK       0
#define LK_XNU_MANIFEST_ERR_MAGIC    (-1)
#define LK_XNU_MANIFEST_ERR_VERSION  (-2)
#define LK_XNU_MANIFEST_ERR_COUNT    (-3)
#define LK_XNU_MANIFEST_ERR_EXTENT   (-4)
#define LK_XNU_MANIFEST_ERR_HASH     (-5)
#define LK_XNU_MANIFEST_ERR_ENTRY    (-6)
#define LK_XNU_MANIFEST_ERR_OVERLAP  (-7)
#define LK_XNU_MANIFEST_ERR_CAPACITY (-8)

struct lk_xnu_window {
    char name[32];
    unsigned long long offset, size;
    unsigned block_size, flags;
    unsigned char sha256[32];
};

/* ---- SHA-256（自带，避免内核/LK/主机三套实现分叉） --------------------- */
struct lk_xnu_sha256 {
    unsigned state[8];
    unsigned long long bits;
    unsigned char buffer[64];
    unsigned used;
};

static const unsigned lk_xnu_sha256_k[64] = {
    0x428a2f98U,0x71374491U,0xb5c0fbcfU,0xe9b5dba5U,0x3956c25bU,0x59f111f1U,0x923f82a4U,0xab1c5ed5U,
    0xd807aa98U,0x12835b01U,0x243185beU,0x550c7dc3U,0x72be5d74U,0x80deb1feU,0x9bdc06a7U,0xc19bf174U,
    0xe49b69c1U,0xefbe4786U,0x0fc19dc6U,0x240ca1ccU,0x2de92c6fU,0x4a7484aaU,0x5cb0a9dcU,0x76f988daU,
    0x983e5152U,0xa831c66dU,0xb00327c8U,0xbf597fc7U,0xc6e00bf3U,0xd5a79147U,0x06ca6351U,0x14292967U,
    0x27b70a85U,0x2e1b2138U,0x4d2c6dfcU,0x53380d13U,0x650a7354U,0x766a0abbU,0x81c2c92eU,0x92722c85U,
    0xa2bfe8a1U,0xa81a664bU,0xc24b8b70U,0xc76c51a3U,0xd192e819U,0xd6990624U,0xf40e3585U,0x106aa070U,
    0x19a4c116U,0x1e376c08U,0x2748774cU,0x34b0bcb5U,0x391c0cb3U,0x4ed8aa4aU,0x5b9cca4fU,0x682e6ff3U,
    0x748f82eeU,0x78a5636fU,0x84c87814U,0x8cc70208U,0x90befffaU,0xa4506cebU,0xbef9a3f7U,0xc67178f2U,
};

static inline unsigned lk_xnu_rotr(unsigned x, unsigned n) { return (x >> n) | (x << (32 - n)); }

static inline void lk_xnu_sha256_block(struct lk_xnu_sha256 *s, const unsigned char *p)
{
    unsigned w[64], a, b, c, d, e, f, g, h, i;
    for (i = 0; i < 16; ++i)
        w[i] = (unsigned)p[i * 4] << 24 | (unsigned)p[i * 4 + 1] << 16 |
               (unsigned)p[i * 4 + 2] << 8 | (unsigned)p[i * 4 + 3];
    for (i = 16; i < 64; ++i) {
        unsigned s0 = lk_xnu_rotr(w[i - 15], 7) ^ lk_xnu_rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        unsigned s1 = lk_xnu_rotr(w[i - 2], 17) ^ lk_xnu_rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    a = s->state[0]; b = s->state[1]; c = s->state[2]; d = s->state[3];
    e = s->state[4]; f = s->state[5]; g = s->state[6]; h = s->state[7];
    for (i = 0; i < 64; ++i) {
        unsigned s1 = lk_xnu_rotr(e, 6) ^ lk_xnu_rotr(e, 11) ^ lk_xnu_rotr(e, 25);
        unsigned ch = (e & f) ^ (~e & g);
        unsigned t1 = h + s1 + ch + lk_xnu_sha256_k[i] + w[i];
        unsigned s0 = lk_xnu_rotr(a, 2) ^ lk_xnu_rotr(a, 13) ^ lk_xnu_rotr(a, 22);
        unsigned maj = (a & b) ^ (a & c) ^ (b & c);
        unsigned t2 = s0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    s->state[0] += a; s->state[1] += b; s->state[2] += c; s->state[3] += d;
    s->state[4] += e; s->state[5] += f; s->state[6] += g; s->state[7] += h;
}

static inline void lk_xnu_sha256_init(struct lk_xnu_sha256 *s)
{
    static const unsigned init[8] = {0x6a09e667U,0xbb67ae85U,0x3c6ef372U,0xa54ff53aU,
                                     0x510e527fU,0x9b05688cU,0x1f83d9abU,0x5be0cd19U};
    for (unsigned i = 0; i < 8; ++i) s->state[i] = init[i];
    s->bits = 0; s->used = 0;
}

static inline void lk_xnu_sha256_update(struct lk_xnu_sha256 *s, const void *data, unsigned long long length)
{
    const unsigned char *p = (const unsigned char *)data;
    while (length) {
        unsigned room = 64U - s->used;
        unsigned take = length < room ? (unsigned)length : room;
        for (unsigned i = 0; i < take; ++i) s->buffer[s->used + i] = p[i];
        s->used += take; p += take; length -= take; s->bits += (unsigned long long)take * 8ULL;
        if (s->used == 64U) { lk_xnu_sha256_block(s, s->buffer); s->used = 0; }
    }
}

static inline void lk_xnu_sha256_final(struct lk_xnu_sha256 *s, unsigned char out[32])
{
    unsigned long long bits = s->bits;
    unsigned char pad = 0x80;
    lk_xnu_sha256_update(s, &pad, 1);
    while (s->used != 56U) { unsigned char zero = 0; lk_xnu_sha256_update(s, &zero, 1); }
    for (int i = 7; i >= 0; --i) { unsigned char byte = (unsigned char)(bits >> (i * 8)); lk_xnu_sha256_update(s, &byte, 1); }
    for (unsigned i = 0; i < 8; ++i) {
        out[i * 4] = (unsigned char)(s->state[i] >> 24);
        out[i * 4 + 1] = (unsigned char)(s->state[i] >> 16);
        out[i * 4 + 2] = (unsigned char)(s->state[i] >> 8);
        out[i * 4 + 3] = (unsigned char)s->state[i];
    }
}

static inline void lk_xnu_sha256(const void *data, unsigned long long length, unsigned char out[32])
{
    struct lk_xnu_sha256 s;
    lk_xnu_sha256_init(&s);
    lk_xnu_sha256_update(&s, data, length);
    lk_xnu_sha256_final(&s, out);
}

/* ---- 小端读取 ---------------------------------------------------------- */
static inline unsigned lk_xnu_le32(const unsigned char *p)
{
    return (unsigned)p[0] | (unsigned)p[1] << 8 | (unsigned)p[2] << 16 | (unsigned)p[3] << 24;
}

static inline unsigned long long lk_xnu_le64(const unsigned char *p)
{
    return (unsigned long long)lk_xnu_le32(p) | (unsigned long long)lk_xnu_le32(p + 4) << 32;
}

static inline int lk_xnu_manifest_selfhash(const unsigned char *page)
{
    unsigned char digest[32];
    lk_xnu_sha256(page, LK_XNU_SELF_HASH_AT, digest);
    for (unsigned i = 0; i < 32; ++i)
        if (digest[i] != page[LK_XNU_SELF_HASH_AT + i]) return 0;
    return 1;
}

static inline int lk_xnu_same_name(const char *a, const char *b)
{
    for (unsigned i = 0; i < 32U; ++i) {
        if (a[i] != b[i]) return 0;
        if (!a[i]) return 1;
    }
    return 1;
}

/* 解析一页（4096 字节）。partition_bytes 是 manifest 所在分区/容器的大小，
 * 用来拒绝“窗口跑出分区”的坏表。成功时返回 0 并填 out/count。 */
static inline int lk_xnu_manifest_parse(const unsigned char *page, unsigned long long partition_bytes,
                                        struct lk_xnu_window *out, unsigned capacity, unsigned *count)
{
    if (!page || !out || !count || capacity == 0) return LK_XNU_MANIFEST_ERR_CAPACITY;
    for (unsigned i = 0; i < 8; ++i)
        if (page[i] != (unsigned char)LK_XNU_MANIFEST_MAGIC[i]) return LK_XNU_MANIFEST_ERR_MAGIC;
    if (lk_xnu_le32(page + 8) != 1U) return LK_XNU_MANIFEST_ERR_VERSION;
    unsigned entries = lk_xnu_le32(page + 12);
    if (entries == 0 || entries > capacity || LK_XNU_ENTRY_FIRST + entries * LK_XNU_ENTRY_BYTES > LK_XNU_SELF_HASH_AT)
        return LK_XNU_MANIFEST_ERR_COUNT;
    if (!lk_xnu_manifest_selfhash(page)) return LK_XNU_MANIFEST_ERR_HASH;
    unsigned long long image_bytes = lk_xnu_le64(page + 16);
    if (image_bytes < LK_XNU_MANIFEST_PAGE || image_bytes > partition_bytes) return LK_XNU_MANIFEST_ERR_EXTENT;

    for (unsigned i = 0; i < entries; ++i) {
        const unsigned char *e = page + LK_XNU_ENTRY_FIRST + i * LK_XNU_ENTRY_BYTES;
        struct lk_xnu_window *w = &out[i];
        unsigned n = 0;
        for (; n < 32U; ++n) { w->name[n] = (char)e[n]; if (!e[n]) break; }
        if (n == 0 || n == 32U) return LK_XNU_MANIFEST_ERR_ENTRY;      /* 空名或没有 NUL */
        w->offset = lk_xnu_le64(e + 32);
        w->size = lk_xnu_le64(e + 40);
        w->block_size = lk_xnu_le32(e + 48);
        w->flags = lk_xnu_le32(e + 52);
        for (unsigned k = 0; k < 32; ++k) w->sha256[k] = e[56 + k];
        if (w->size == 0 || w->size % LK_XNU_MANIFEST_PAGE || w->offset % LK_XNU_MANIFEST_PAGE)
            return LK_XNU_MANIFEST_ERR_ENTRY;
        if (w->offset < LK_XNU_MANIFEST_PAGE || w->offset + w->size > image_bytes)
            return LK_XNU_MANIFEST_ERR_EXTENT;
        if (w->block_size != 512U || (w->flags & 3U) == 0) return LK_XNU_MANIFEST_ERR_ENTRY;
        for (unsigned j = 0; j < i; ++j) {
            if (w->offset < out[j].offset + out[j].size && out[j].offset < w->offset + w->size)
                return LK_XNU_MANIFEST_ERR_OVERLAP;
            if (lk_xnu_same_name(w->name, out[j].name)) return LK_XNU_MANIFEST_ERR_ENTRY;
        }
    }
    *count = entries;
    return LK_XNU_MANIFEST_OK;
}

static inline const struct lk_xnu_window *lk_xnu_manifest_find(const struct lk_xnu_window *windows,
                                                              unsigned count, const char *name)
{
    if (!windows || !name) return 0;
    for (unsigned i = 0; i < count; ++i) {
        unsigned k = 0;
        while (k < 32U && windows[i].name[k] && windows[i].name[k] == name[k]) ++k;
        if (k < 32U && windows[i].name[k] == name[k]) return &windows[i];
    }
    return 0;
}

#endif /* LK_XNU_MANIFEST_H */