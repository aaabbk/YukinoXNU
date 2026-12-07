#pragma once

/* MT6989 UART0 console. The port is inherited from the bootloader: these
 * functions never program baud rate, pin mux or clocks, and they refuse to
 * write when the block does not answer (no clock, or no such port). */
int lk_platform_uart_ready(void);
void lk_platform_uart_putc(char c);
void lk_platform_uart_puts(const char *text);
