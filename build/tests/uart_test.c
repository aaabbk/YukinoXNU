/* Host regression for the MT6989 UART console.
 *
 * The loader inherits this port from the bootloader and must never hang on it:
 * an unclocked block reads back all ones, a byte has to wait for THRE, and a
 * newline must be expanded to CRLF. The test provides the two probe
 * primitives, so no device or /dev/mem is involved.
 */
#include <stdio.h>
#include <string.h>
#include <lk/types.h>

#include <platform/uart.h>

#define UART_BASE 0x11001000UL
#define UART_LSR 0x14U

static unsigned char fake[0x100];
static int reads, writes, stuck;
static char captured[256];
static int captured_len;

int lk_probe_read32(const volatile lk_u32 *address, lk_u32 *value)
{
    ++reads;
    unsigned offset = (unsigned)((lk_uptr)address - UART_BASE);
    if (offset >= sizeof(fake)) return -1;
    if (stuck) { *value = 0xffffffffU; return 0; }
    *value = fake[offset];
    return 0;
}

int lk_probe_write32(volatile lk_u32 *address, lk_u32 value)
{
    ++writes;
    unsigned offset = (unsigned)((lk_uptr)address - UART_BASE);
    if (offset >= sizeof(fake)) return -1;
    if (offset == 0 && captured_len + 1 < (int)sizeof(captured))
        captured[captured_len++] = (char)value;
    fake[offset] = (unsigned char)value;
    return 0;
}

int lk_probe_read16(const volatile __UINT16_TYPE__ *address, lk_u32 *value)
{
    (void)address; (void)value; return -1;
}

int lk_probe_dsu110(lk_u64 *value)
{
    (void)value; return -1;
}

static int failures;

static void check(int condition, const char *name)
{
    if (!condition) { printf("FAIL %s\n", name); ++failures; }
}

int main(void)
{
    memset(fake, 0, sizeof(fake));
    fake[UART_LSR] = 0x20; /* THRE set: the port can accept a byte. */
    stuck = 0; reads = writes = captured_len = 0;

    check(lk_platform_uart_ready() == 1, "clocked port is usable");
    lk_platform_uart_puts("ok");
    check(captured_len == 2 && !memcmp(captured, "ok", 2), "bytes reach THR");

    captured_len = 0;
    lk_platform_uart_putc('\n');
    check(captured_len == 2 && captured[0] == '\r' && captured[1] == '\n',
          "newline becomes CRLF");

    /* A port that never reports THRE must not spin forever. The first write
     * times out and switches the port off; later output is dropped entirely. */
    fake[UART_LSR] = 0x00;
    captured_len = 0;
    int before = writes;
    lk_platform_uart_putc('x');
    check(captured_len == 0, "no byte written without THRE");
    check(writes - before == 0, "bounded wait, then the port is dropped");
    lk_platform_uart_puts("dead");
    check(captured_len == 0, "a dropped port stays silent");

    if (failures) { printf("%d UART test(s) failed\n", failures); return 1; }
    printf("uart_test: all cases passed\n");
    return 0;
}
