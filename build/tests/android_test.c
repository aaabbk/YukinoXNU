#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <lzma.h>

#include "../../devices/mediatek/xiaomi-corot/android/android.c"

/* The chainload scan reads the RAM-bank bound main.c records here. */
volatile struct lk_boot_status lk_boot_status;

/* Host stand-ins for the log API the chainload code prints through. */
void lk_puts(const char *text) { fputs(text, stdout); }
void lk_puthex(lk_u64 value) { printf("%llx", (unsigned long long)value); }
void lk_putdec(lk_u64 value) { printf("%llu", (unsigned long long)value); }

/* Host stand-in for the loader base the footprint check uses. */
unsigned char test_image_base[64];
void lk_android_chain_entry(void *fdt, void *source, lk_u64 bytes,
                            void *entry, void *stub)
{
    printf("chain-entry fdt=%p source=%p bytes=%llu entry=%p stub=%p\n",
           fdt, source, (unsigned long long)bytes, entry, stub);
}

/* The concatenated initrd region as the stock loader would hand it over:
 * an optional leading XNU bundle segment, then the YKAL payload. Sized
 * past the decoder's scan window so out-of-window cases are testable. */
static unsigned char initrd[2 << 20];

static void t32(unsigned char *at, lk_u32 value)
{
    at[0] = value >> 24;
    at[1] = value >> 16;
    at[2] = value >> 8;
    at[3] = value;
}

static void put_le32(unsigned char *at, lk_u32 value)
{
    at[0] = value;
    at[1] = value >> 8;
    at[2] = value >> 16;
    at[3] = value >> 24;
}

static void put_be64(unsigned char *at, lk_u64 value)
{
    t32(at, (lk_u32)(value >> 32));
    t32(at + 4, (lk_u32)value);
}

static void put_le64(unsigned char *at, lk_u64 value)
{
    put_le32(at, (lk_u32)value);
    put_le32(at + 4, (lk_u32)(value >> 32));
}

/* Same LZMA1 alone container the build side produces. */
static unsigned long lzma_of(const unsigned char *data, unsigned long length,
                             unsigned char *out, unsigned long out_size)
{
    lzma_options_lzma options;
    if (lzma_lzma_preset(&options, 9)) return 0;
    lzma_stream stream = LZMA_STREAM_INIT;
    if (lzma_alone_encoder(&stream, &options) != LZMA_OK) return 0;
    stream.next_in = data;
    stream.avail_in = (unsigned)length;
    stream.next_out = out;
    stream.avail_out = (unsigned)out_size;
    unsigned long used = 0;
    for (;;) {
        int status = lzma_code(&stream, LZMA_FINISH);
        used = (unsigned long)(stream.next_out - out);
        if (status == LZMA_STREAM_END) break;
        if (status != LZMA_OK) {
            lzma_end(&stream);
            return 0;
        }
        if (!stream.avail_out) {
            lzma_end(&stream);
            return 0;
        }
    }
    lzma_end(&stream);
    return used;
}

static const char *const sample_bootargs =
    "console=tty0 root=/dev/ram rcupdate.rcu_expedited=1 "
    "androidboot.mode=normal androidboot.slot_suffix=_b "
    "firmware_class.path=/vendor/etc/firmware bootconfig "
    "androidboot.verifiedbootstate=orange";

static unsigned char fdt[4096];
static unsigned char strtab[1024];
static unsigned int fdt_len, strtab_len;

static unsigned int intern(const char *name)
{
    unsigned int offset = strtab_len;
    unsigned int span = strlen(name) + 1;
    memcpy(strtab + strtab_len, name, span);
    strtab_len += span;
    return offset;
}

static void token(unsigned int value)
{
    t32(fdt + fdt_len, value);
    fdt_len += 4;
}

static void node(const char *name)
{
    token(1);
    unsigned int span = strlen(name) + 1;
    memcpy(fdt + fdt_len, name, span);
    fdt_len += (span + 3) & ~3U;
}

static void property(const char *name, const void *value, unsigned int length)
{
    token(3);
    token(length);
    token(intern(name));
    memcpy(fdt + fdt_len, value, length);
    fdt_len += (length + 3) & ~3U;
}

/* Build a tree whose chosen node carries the given initrd bounds (an
 * address range inside the initrd buffer) and optional bootargs. */
static void build_fdt(const unsigned char *initrd_begin,
                      const unsigned char *initrd_finish,
                      const char *bootargs, unsigned int capacity)
{
    unsigned char bounds[16];
    put_be64(bounds, (lk_u64)(lk_uptr)initrd_begin);
    put_be64(bounds + 8, (lk_u64)(lk_uptr)initrd_finish);
    fdt_len = 56;
    strtab_len = 0;
    memset(fdt, 0, sizeof(fdt));
    memset(strtab, 0, sizeof(strtab));
    node("");
    node("chosen");
    if (bootargs) {
        char value[2048];
        assert(capacity >= strlen(bootargs) + 1);
        memset(value, 0, sizeof(value));
        strcpy(value, bootargs);
        property("bootargs", value, capacity);
    }
    property("linux,initrd-start", bounds, 8);
    property("linux,initrd-end", bounds + 8, 8);
    token(2);
    token(2);
    token(9);
    memcpy(fdt + fdt_len, strtab, strtab_len);
    t32(fdt, 0xd00dfeed);
    t32(fdt + 4, fdt_len + strtab_len);
    t32(fdt + 8, 56);
    t32(fdt + 12, fdt_len);
    t32(fdt + 16, 40);
    t32(fdt + 20, 17);
    t32(fdt + 24, 16);
    t32(fdt + 28, 0);
    t32(fdt + 32, strtab_len);
    t32(fdt + 36, fdt_len - 56);
}

/* The registered tree must outlive the helper that builds it. */
static struct lk_fdt notify_tree;

/* Place a payload blob into the initrd buffer at `offset` and rebuild
 * the tree around the resulting region. Returns the payload end. */
static unsigned char *place_payload(unsigned int offset, const char *magic,
                                    lk_u64 text_offset, lk_u64 declared,
                                    const unsigned char *stream,
                                    unsigned long stream_len)
{
    memcpy(initrd + offset, magic, 4);
    put_le64(initrd + offset + 4, text_offset);
    put_le64(initrd + offset + 12, declared);
    put_le64(initrd + offset + 20, stream_len);
    memcpy(initrd + offset + 28, stream, stream_len);
    unsigned char *end = initrd + offset + 28 + stream_len;
    build_fdt(initrd, end, 0, 0);
    assert(lk_fdt_open(fdt, sizeof(fdt), &notify_tree) == 0);
    lk_platform_android_notify(&notify_tree);
    return end;
}

static void write_header(unsigned char *image, lk_u32 code0, lk_u32 code1,
                         lk_u64 text_offset, lk_u64 image_size)
{
    memset(image, 0, 128);
    put_le32(image, code0);
    put_le32(image + 4, code1);
    put_le64(image + 8, text_offset);
    put_le64(image + 16, image_size);
    put_le32(image + 56, 0x644d5241U);
}

int main(void)
{
    struct lk_fdt tree;
    lk_u64 value, produced;
    unsigned char plain[8192], stream[16384], output[16384];

    /* Round trip over mixed content: literals, matches and repeated
     * distances all appear. */
    srand(7);
    for (unsigned i = 0; i < 1024; i++) plain[i] = (unsigned char)rand();
    for (unsigned i = 1024; i < 2824; i++) plain[i] = "REPEAT"[i % 6];
    for (unsigned i = 2824; i < 3336; i++) plain[i] = (unsigned char)rand();
    for (unsigned i = 3336; i < 3336 + 200; i++) plain[i] = plain[i - 1000];
    unsigned long stream_len = lzma_of(plain, 3536, stream, sizeof(stream));
    assert(stream_len && stream_len < 4000);

    /* Output cap exactly the payload size: the decode finishes when the
     * buffer is full even before any end marker. */
    assert(lzma_decode(stream, stream_len, output, 3536, &produced) == 0);
    assert(produced == 3536 && memcmp(output, plain, 3536) == 0);

    /* Larger cap: the stream's end marker terminates the decode. */
    assert(lzma_decode(stream, stream_len, output, sizeof(output),
                       &produced) == 0);
    assert(produced == 3536 && memcmp(output, plain, 3536) == 0);

    /* All-zero payload: short-rep and rep0-match paths. */
    memset(plain, 0, 4096);
    stream_len = lzma_of(plain, 4096, stream, sizeof(stream));
    assert(stream_len && stream_len < 200);
    assert(lzma_decode(stream, stream_len, output, sizeof(output),
                       &produced) == 0);
    assert(produced == 4096);

    /* Malformed streams are refused. */
    assert(lzma_decode(stream, 10, output, sizeof(output), &produced) == -1);
    stream_len = lzma_of(plain, 240, stream, sizeof(stream));
    stream[0] = 225; /* impossible props byte */
    assert(lzma_decode(stream, stream_len, output, sizeof(output),
                       &produced) == -1);
    stream_len = lzma_of(plain, 240, stream, sizeof(stream));
    assert(lzma_decode(stream, stream_len / 2, output, sizeof(output),
                       &produced) == -1); /* truncated mid-stream */
    stream_len = lzma_of(plain, 240, stream, sizeof(stream));
    stream[13] ^= 0xff; /* corrupt the range coder seed */
    assert(lzma_decode(stream, stream_len, output, sizeof(output),
                       &produced) == -1);

    /* Header validation matrix on decoded bytes. */
    write_header(plain, 0x14000010, 0, 0, 48168960);
    lk_u64 text_offset, declared;
    assert(image_header_fields(plain, &text_offset, &declared) == 1 &&
           text_offset == 0 && declared == 48168960);
    write_header(plain, 0xfa405a4d, 0x14a1bfff, 0, 48168960);
    assert(image_header_fields(plain, &text_offset, &declared) == 1);
    write_header(plain, 0x91005a4d, 0, 0, 48168960);
    assert(image_header_fields(plain, &text_offset, &declared) == 1);
    write_header(plain, 0x14000010, 0, 0, 0x10000);
    assert(image_header_fields(plain, &text_offset, &declared) == 0);
    write_header(plain, 0x14000010, 0, 0x300000, 48168960);
    assert(image_header_fields(plain, &text_offset, &declared) == 0);
    write_header(plain, 0xd503201f, 0, 0, 48168960);
    assert(image_header_fields(plain, &text_offset, &declared) == 0);
    write_header(plain, 0x14000010, 0, 0, 48168960);
    put_le32(plain + 56, 0x644d5242);
    assert(image_header_fields(plain, &text_offset, &declared) == 0);

    /* The menu probe reads the initrd through the registered tree. */
    for (unsigned i = 0; i < 240; i++)
        plain[i] = (unsigned char)("hello world "[i % 12]);
    stream_len = lzma_of(plain, 240, stream, sizeof(stream));
    assert(stream_len);

    /* Without a notified tree the payload is invisible. */
    lk_platform_android_notify(0);
    assert(lk_platform_android_present() == 0);

    /* A payload at the front of the initrd is found. */
    place_payload(0, "YKAL", 0, 48168960, stream, stream_len);
    assert(lk_platform_android_present() == 1);

    /* The scan tolerates a leading XNU bundle segment. */
    memset(initrd, 0, 4096);
    initrd[0] = 0x1f; /* gzip cpio bytes fail the YKAL magic check */
    initrd[1] = 0x8b;
    place_payload(2048, "YKAL", 0, 48168960, stream, stream_len);
    assert(lk_platform_android_present() == 1);

    /* A broken magic hides the payload. */
    place_payload(0, "YKOX", 0, 48168960, stream, stream_len);
    assert(lk_platform_android_present() == 0);

    /* Implausible header fields are rejected. */
    place_payload(0, "YKAL", 0x300000, 48168960, stream, stream_len);
    assert(lk_platform_android_present() == 0);
    place_payload(0, "YKAL", 0, 0, stream, stream_len);
    assert(lk_platform_android_present() == 0);

    /* A stream running past the initrd end is rejected. */
    place_payload(0, "YKAL", 0, 48168960, stream, stream_len);
    {
        /* shrink the initrd end below the stream end */
        unsigned char *end = initrd + 28 + stream_len;
        build_fdt(initrd, end - 16, 0, 0);
        assert(lk_fdt_open(fdt, sizeof(fdt), &tree) == 0);
        lk_platform_android_notify(&tree);
        assert(lk_platform_android_present() == 0);
    }

    /* A payload deep inside the initrd (vendor ramdisk territory) is
     * still found: the scan covers the whole region. */
    memset(initrd, 0, sizeof(initrd));
    place_payload((2 << 20) - 4096, "YKAL", 0, 48168960, stream, stream_len);
    assert(lk_platform_android_present() == 1);

    /* A tree without initrd bounds hides the payload. */
    build_fdt(0, 0, sample_bootargs, 512);
    assert(lk_fdt_open(fdt, sizeof(fdt), &tree) == 0);
    lk_platform_android_notify(&tree);
    assert(lk_platform_android_present() == 0);

    /* The recovery rewrite keeps the property length, drops the
     * androidboot and bootconfig tokens, and appends the recovery set. */
    build_fdt(initrd, initrd + 4096, sample_bootargs, 512);
    assert(lk_fdt_open(fdt, sizeof(fdt), &tree) == 0);
    assert(lk_fdt_chosen_u64(&tree, "linux,initrd-start", &value) == 0 &&
           value == (lk_u64)(lk_uptr)initrd);
    assert(lk_fdt_chosen_u64(&tree, "linux,initrd-end", &value) == 0 &&
           value == (lk_u64)(lk_uptr)(initrd + 4096));
    assert(rewrite_recovery_bootargs(&tree) == 0);
    {
        const unsigned char *data;
        lk_u32 size;
        assert(lk_fdt_chosen_property(&tree, "bootargs", &data, &size) == 0);
        assert(size == 512);
        const char *expected =
            "console=tty0 root=/dev/ram rcupdate.rcu_expedited=1 "
            "firmware_class.path=/vendor/etc/firmware "
            "androidboot.force_normal_boot=0 androidboot.mode=recovery "
            "androidboot.hardware=mt6985 androidboot.slot_suffix=_b "
            "androidboot.verifiedbootstate=orange "
            "androidboot.boot_devices=bootdevice,soc/112b0000.ufshci,"
            "112b0000.ufshci";
        assert(strlen(expected) + 1 <= size);
        assert(memcmp(data, expected, strlen(expected) + 1) == 0);
        for (lk_u32 i = strlen(expected) + 1; i < size; i++)
            assert(data[i] == 0);
        assert(tree.chosen_size >= size);
    }

    /* A property without room for the recovery tokens must be refused. */
    build_fdt(initrd, initrd + 4096, "console=tty0", 13);
    assert(lk_fdt_open(fdt, sizeof(fdt), &tree) == 0);
    assert(rewrite_recovery_bootargs(&tree) == -1);

    /* A tree without bootargs must be refused. */
    build_fdt(initrd, initrd + 4096, 0, 0);
    assert(lk_fdt_open(fdt, sizeof(fdt), &tree) == 0);
    assert(rewrite_recovery_bootargs(&tree) == -1);

    puts("Android initrd payload, LZMA and recovery bootargs tests passed");
    return 0;
}
