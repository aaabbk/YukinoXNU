/* MT6989 UART0: the loader's serial console.
 *
 * The bootloader already drives this port for its own boot log (the stock
 * k60u/lk.img carries the little-endian constant 0x11001000), and the live
 * device tree describes it as a standard 8250-compatible block:
 *
 *   serial@11001000  compatible "mediatek,mt6577-uart"
 *                    reg <0 0x11001000 0 0x1000>  status "okay"
 *                    txpin <203>  rxpin <204>
 *
 * so nothing here reprograms the baud rate, the pin mux or the clock: this
 * image inherits a configured port and only writes bytes. That is also why
 * the driver stays polled and register-only - re-initialising a port the
 * firmware just configured is the easiest way to lose the console.
 *
 * Register map per drivers/tty/serial/8250/8250_mtk.c (vendor source):
 * THR/RBR/DLL at 0x00, LCR at 0x0c, LSR at 0x14 with THRE in bit 5.
 */
#include <platform/uart.h>
#include <lk/probe.h>

#define UART0_BASE 0x11001000UL
#define UART_REG_THR 0x00U
#define UART_REG_LSR 0x14U
#define UART_LSR_THRE (1U << 5)

/* -1 unknown, 0 unusable, 1 usable. A port whose registers read all ones or
 * all zeros is not clocked; writing to it would either hang waiting for THRE
 * or silently drop every byte. */
static int usable = -1;

static int probe(void)
{
    lk_u32 status = 0;
    if (lk_probe_read32((const volatile lk_u32 *)(lk_uptr)(UART0_BASE + UART_REG_LSR),
                        &status))
        return 0;
    return status && status != 0xffffffffU;
}

int lk_platform_uart_ready(void)
{
    if (usable < 0) usable = probe();
    return usable;
}

/* Wait for room in the FIFO. Returns 1 when the byte may be written. A wait
 * that never completes means the block is not clocked after all (the bootloader
 * may have gated it): disable the port instead of stalling the boot. */
static int wait_tx(void)
{
    for (lk_u32 spin = 0; spin < 200000; ++spin) {
        lk_u32 status = 0;
        if (lk_probe_read32((const volatile lk_u32 *)(lk_uptr)(UART0_BASE + UART_REG_LSR),
                            &status))
            break;
        if (status & UART_LSR_THRE) return 1;
    }
    usable = 0;
    return 0;
}

void lk_platform_uart_putc(char c)
{
    if (!lk_platform_uart_ready()) return;
    if (c == '\n') {
        /* Terminals expect CR before LF; the panel renderer does not care. */
        if (!wait_tx()) return;
        (void)lk_probe_write32((volatile lk_u32 *)(lk_uptr)(UART0_BASE + UART_REG_THR), '\r');
    }
    if (!wait_tx()) return;
    (void)lk_probe_write32((volatile lk_u32 *)(lk_uptr)(UART0_BASE + UART_REG_THR),
                           (lk_u32)(unsigned char)c);
}

void lk_platform_uart_puts(const char *text)
{
    if (!text || !lk_platform_uart_ready()) return;
    while (*text) lk_platform_uart_putc(*text++);
}
