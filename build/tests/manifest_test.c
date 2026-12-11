/* SHNGROOT manifest 解析的主机测试。
 *
 *   make -f build/tests.mk out/tests/manifest_test && ./out/tests/manifest_test
 *   ./out/tests/manifest_test /root/XNU/输出/manifest.bin     # 再验一份真镜像的 manifest
 *
 * 覆盖：SHA-256 已知向量、合法三窗口、以及 magic/version/count/自哈希/对齐/
 * 越界/重叠/重名 等拒绝路径。真文件用 work/ios-image 生成的那份（OS/SystemOS/App）。
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <lk/xnu_manifest.h>

static void put_le32(unsigned char *p, unsigned v)
{
    p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16); p[3] = (unsigned char)(v >> 24);
}

static void put_le64(unsigned char *p, unsigned long long v)
{
    put_le32(p, (unsigned)v); put_le32(p + 4, (unsigned)(v >> 32));
}

static void put_sha(unsigned char *p, unsigned char value)
{
    for (unsigned i = 0; i < 32; ++i) p[i] = (unsigned char)(value + i);
}

struct entry { const char *name; unsigned long long offset, size; unsigned flags; };

/* 造一页合法 manifest；返回 count。partition/image 大小给足。 */
static unsigned build_page(unsigned char *page, const struct entry *entries, unsigned count,
                           unsigned long long image_bytes)
{
    memset(page, 0, LK_XNU_MANIFEST_PAGE);
    memcpy(page, LK_XNU_MANIFEST_MAGIC, 8);
    put_le32(page + 8, 1);
    put_le32(page + 12, count);
    put_le64(page + 16, image_bytes);
    for (unsigned i = 0; i < count; ++i) {
        unsigned char *e = page + LK_XNU_ENTRY_FIRST + i * LK_XNU_ENTRY_BYTES;
        size_t n = strlen(entries[i].name);
        memcpy(e, entries[i].name, n < 32 ? n : 31);
        put_le64(e + 32, entries[i].offset);
        put_le64(e + 40, entries[i].size);
        put_le32(e + 48, 512);
        put_le32(e + 52, entries[i].flags);
        put_sha(e + 56, (unsigned char)(0x10 + i));
    }
    lk_xnu_sha256(page, LK_XNU_SELF_HASH_AT, page + LK_XNU_SELF_HASH_AT);
    return count;
}

static void hash_vectors(void)
{
    unsigned char digest[32];
    static const char abc[] = "abc";
    lk_xnu_sha256(abc, 3, digest);
    for (unsigned i = 0; i < 32; ++i) {
        char hex[3]; snprintf(hex, sizeof hex, "%02x", digest[i]);
        static const char want[] = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
        assert(!memcmp(hex, want + i * 2, 2));
    }
    lk_xnu_sha256("", 0, digest);
    for (unsigned i = 0; i < 32; ++i) {
        char hex[3]; snprintf(hex, sizeof hex, "%02x", digest[i]);
        static const char want[] = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
        assert(!memcmp(hex, want + i * 2, 2));
    }
    unsigned char *zeros = calloc(1, 1048576);
    assert(zeros);
    lk_xnu_sha256(zeros, 1048576, digest);
    for (unsigned i = 0; i < 32; ++i) {
        char hex[3]; snprintf(hex, sizeof hex, "%02x", digest[i]);
        static const char want[] = "30e14955ebf1352266dc2ff8067e68104607e750abb9d3b36582b8af909fcb58";
        assert(!memcmp(hex, want + i * 2, 2));
    }
    free(zeros);
    printf("ok  sha256 已知向量（abc / 空串 / 1 MiB 零）\n");
}

static void synthetic(void)
{
    static unsigned char page[LK_XNU_MANIFEST_PAGE];
    struct lk_xnu_window windows[LK_XNU_WINDOWS_MAX];
    unsigned count = 0;
    /* 与真镜像同形的三个窗口（64 MiB 分区，1 MiB manifest 区） */
    const struct entry entries[] = {
        {"OS",        1048576ULL,        8ULL << 20, 1},
        {"SystemOS",  (10ULL << 20),     4ULL << 20, 1},
        {"App",       (14ULL << 20),     1ULL << 20, 1},
    };
    unsigned long long image = entries[2].offset + entries[2].size;
    build_page(page, entries, 3, image);
    assert(lk_xnu_manifest_parse(page, 64ULL << 20, windows, LK_XNU_WINDOWS_MAX, &count) == LK_XNU_MANIFEST_OK);
    assert(count == 3);
    assert(!strcmp(windows[0].name, "OS") && windows[0].offset == entries[0].offset &&
           windows[0].size == entries[0].size && windows[0].block_size == 512 && windows[0].flags == 1);
    assert(!strcmp(windows[1].name, "SystemOS"));
    assert(!strcmp(windows[2].name, "App"));
    const struct lk_xnu_window *found = lk_xnu_manifest_find(windows, count, "SystemOS");
    assert(found && found->offset == entries[1].offset);
    assert(!lk_xnu_manifest_find(windows, count, "Data"));
    printf("ok  合法三窗口 OS/SystemOS/App（count=3, image=%llu）\n", image);

    /* magic */
    page[0] ^= 0xff;
    assert(lk_xnu_manifest_parse(page, 64ULL << 20, windows, LK_XNU_WINDOWS_MAX, &count) == LK_XNU_MANIFEST_ERR_MAGIC);
    page[0] ^= 0xff;
    /* version */
    put_le32(page + 8, 2);
    assert(lk_xnu_manifest_parse(page, 64ULL << 20, windows, LK_XNU_WINDOWS_MAX, &count) == LK_XNU_MANIFEST_ERR_VERSION);
    put_le32(page + 8, 1);
    /* count 0 */
    put_le32(page + 12, 0);
    assert(lk_xnu_manifest_parse(page, 64ULL << 20, windows, LK_XNU_WINDOWS_MAX, &count) == LK_XNU_MANIFEST_ERR_COUNT);
    /* count 超过容量（表内声明 32 项，callback 只给 8） */
    put_le32(page + 12, 32);
    assert(lk_xnu_manifest_parse(page, 64ULL << 20, windows, LK_XNU_WINDOWS_MAX, &count) == LK_XNU_MANIFEST_ERR_COUNT);
    /* 自哈希被改 */
    build_page(page, entries, 3, image);
    page[LK_XNU_SELF_HASH_AT] ^= 0xff;
    assert(lk_xnu_manifest_parse(page, 64ULL << 20, windows, LK_XNU_WINDOWS_MAX, &count) == LK_XNU_MANIFEST_ERR_HASH);
    /* 窗口 offset 不对齐 */
    {
        struct entry bad[1] = {{"OS", 1048576ULL + 512ULL, 1ULL << 20, 1}};
        build_page(page, bad, 1, (1ULL << 20) + 1048576ULL + 512ULL);
        assert(lk_xnu_manifest_parse(page, 64ULL << 20, windows, LK_XNU_WINDOWS_MAX, &count) == LK_XNU_MANIFEST_ERR_ENTRY);
    }
    /* 窗口跑出 image_bytes */
    {
        struct entry bad[1] = {{"OS", 1048576ULL, 8ULL << 20, 1}};
        build_page(page, bad, 1, 2ULL << 20);
        assert(lk_xnu_manifest_parse(page, 64ULL << 20, windows, LK_XNU_WINDOWS_MAX, &count) == LK_XNU_MANIFEST_ERR_EXTENT);
    }
    /* 重叠 */
    {
        struct entry bad[2] = {{"OS", 1ULL << 20, 4ULL << 20, 1}, {"SystemOS", 3ULL << 20, 4ULL << 20, 1}};
        build_page(page, bad, 2, 8ULL << 20);
        assert(lk_xnu_manifest_parse(page, 64ULL << 20, windows, LK_XNU_WINDOWS_MAX, &count) == LK_XNU_MANIFEST_ERR_OVERLAP);
    }
    /* 重名 */
    {
        struct entry bad[2] = {{"OS", 1ULL << 20, 1ULL << 20, 1}, {"OS", 3ULL << 20, 1ULL << 20, 1}};
        build_page(page, bad, 2, 8ULL << 20);
        assert(lk_xnu_manifest_parse(page, 64ULL << 20, windows, LK_XNU_WINDOWS_MAX, &count) == LK_XNU_MANIFEST_ERR_ENTRY);
    }
    /* image_bytes 超过分区 */
    {
        struct entry good[1] = {{"OS", 1ULL << 20, 1ULL << 20, 1}};
        build_page(page, good, 1, 2ULL << 20);
        assert(lk_xnu_manifest_parse(page, 1ULL << 20, windows, LK_XNU_WINDOWS_MAX, &count) == LK_XNU_MANIFEST_ERR_EXTENT);
    }
    printf("ok  拒绝路径：magic/version/count/自哈希/对齐/越界/重叠/重名/超分区\n");
}

static int real_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) { printf("FAIL 打不开 %s\n", path); return 1; }
    unsigned char *page = malloc(LK_XNU_MANIFEST_PAGE);
    if (!page || fread(page, 1, LK_XNU_MANIFEST_PAGE, f) != LK_XNU_MANIFEST_PAGE) {
        printf("FAIL %s 短于 4096 字节\n", path); fclose(f); free(page); return 1;
    }
    fclose(f);
    struct lk_xnu_window windows[LK_XNU_WINDOWS_MAX];
    unsigned count = 0;
    int status = lk_xnu_manifest_parse(page, 90194280448ULL, windows, LK_XNU_WINDOWS_MAX, &count);
    free(page);
    if (status) { printf("FAIL %s status=%d\n", path, status); return 1; }
    printf("ok  真镜像 %s：windows=%u\n", path, count);
    for (unsigned i = 0; i < count; ++i)
        printf("      %-9s off=%llu MiB  size=%llu MiB  block=%u flags=%u sha=%02x%02x%02x%02x…\n",
               windows[i].name, windows[i].offset >> 20, windows[i].size >> 20,
               windows[i].block_size, windows[i].flags,
               windows[i].sha256[0], windows[i].sha256[1], windows[i].sha256[2], windows[i].sha256[3]);
    /* 真镜像的期望值（2026-12-11 定稿、已刷入 sdc95） */
    assert(count == 5);
    assert(!strcmp(windows[0].name, "OS") && windows[0].offset == 69022515200ULL &&
           windows[0].size == 10615783424ULL && windows[0].flags == 1);
    assert(!strcmp(windows[1].name, "SystemOS") && windows[1].offset == 79638298624ULL &&
           windows[1].size == 6331301888ULL && windows[1].flags == 1);
    assert(!strcmp(windows[2].name, "App") && windows[2].offset == 85969600512ULL &&
           windows[2].size == 16777216ULL && windows[2].flags == 1);
    /* 可写窗口：Log（内核启动日志）与 Export，512 字节块、flags=2、sha 全零 */
    assert(!strcmp(windows[3].name, "Log") && windows[3].offset == 68720525312ULL &&
           windows[3].size == 33554432ULL && windows[3].flags == 2);
    assert(!strcmp(windows[4].name, "Export") && windows[4].offset == 68754079744ULL &&
           windows[4].size == 268435456ULL && windows[4].flags == 2);
    printf("ok  真镜像窗口偏移/大小与 report.json 一致\n");
    return 0;
}

int main(int argc, char **argv)
{
    hash_vectors();
    synthetic();
    if (argc > 1) return real_file(argv[1]);
    printf("PASS（未给真镜像路径；传一个 manifest 1 MiB 文件可再加一轮真数据校验）\n");
    return 0;
}