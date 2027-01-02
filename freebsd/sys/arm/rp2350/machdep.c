/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * FreeBSD/RP2350 (Cortex-M33) machine-dependent layer:
 * early console, identity, panic and minimal critical sections.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/cons.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/mutex.h>
#include <sys/priv.h>
#include <sys/proc.h>
#include <sys/sx.h>
#include <sys/sysctl.h>
#include <sys/tty.h>
#include <sys/uio.h>
#include <sys/stdarg.h>

struct thread *rp2350_curthread;
void *rp2350_tls;
const char machine[] = "arm";
const char version[] = "FreeBSD 15.2-RELEASE-p0 RP2350 (Cortex-M33)";
const char compiler_version[] = "clang (RP2350 bare-metal target)";

#define RP2350_UART0 ((volatile uint32_t *)0x40070000)
#define RP2350_IO_BANK0 ((volatile uint32_t *)0x40028000)
#define RP2350_PADS_BANK0 ((volatile uint32_t *)0x40038000)
#define RP2350_RESETS ((volatile uint32_t *)0x40020000)

#define RP_CONSOLE_RX_RING 128
static volatile uint8_t rp_console_rx[RP_CONSOLE_RX_RING];
static volatile uint32_t rp_console_rx_head;
static volatile uint32_t rp_console_rx_tail;

void rp_usb_cdc_poll(void);
void rp_usb_cdc_putc(int c);
void rp_usb_cdc_init(void);
int rp_usb_cdc_configured(void);
int rp_usb_cdc_take_attach_message(void);

void
rp_console_rx_push(uint8_t c)
{
	uint32_t next = (rp_console_rx_tail + 1) % RP_CONSOLE_RX_RING;

	if (next != rp_console_rx_head) {
		rp_console_rx[rp_console_rx_tail] = c;
		rp_console_rx_tail = next;
	}
}

void
rp_console_poll(void)
{
	/* PL011 UARTFR.RXFE (bit 4) is set when the receive FIFO is empty. */
	while ((RP2350_UART0[0x18 / 4] & (1u << 4)) == 0) {
		uint8_t c = (uint8_t)(RP2350_UART0[0] & 0xff);
		rp_console_rx_push(c);
	}
	rp_usb_cdc_poll();
	if (rp_usb_cdc_take_attach_message())
		cnputs("rp2350: usb: CDC ACM console attached\n");
}

int
rp_console_getc(char *out)
{
	rp_console_poll();
	if (rp_console_rx_head == rp_console_rx_tail)
		return (0);
	*out = (char)rp_console_rx[rp_console_rx_head];
	rp_console_rx_head = (rp_console_rx_head + 1) %
	    RP_CONSOLE_RX_RING;
	return (1);
}

void
rp2350_console_init(void)
{
	/* Release UART0, IO_BANK0 and PADS_BANK0 resets via RESETS_RESET_CLR. */
	RP2350_RESETS[0x3000 / 4] = (1u << 26) | (1u << 6) | (1u << 9);
	/* GP0 = UART0 TX, GP1 = UART0 RX, function 2. */
	RP2350_IO_BANK0[0x04 / 4] = 2;
	RP2350_IO_BANK0[0x0c / 4] = 2;
	RP2350_PADS_BANK0[0x04 / 4] = 0x56;
	RP2350_PADS_BANK0[0x0c / 4] = 0x56;
	/* 115200 8N1 from clk_peri = 150 MHz: IBRD 81, FBRD 24.  Disable the
	 * UART while configuring the baud divisor, then enable TX/RX and the
	 * 8-bit FIFOs. */
	RP2350_UART0[0x30 / 4] = 0;
	RP2350_UART0[0x24 / 4] = 81;
	RP2350_UART0[0x28 / 4] = 24;
	RP2350_UART0[0x2c / 4] = (3u << 5) | (1u << 4);
	RP2350_UART0[0x30 / 4] = (1u << 0) | (1u << 8) | (1u << 9);
	/* Drop any pre-console RX FIFO contents so stale bytes cannot become
	 * the first console shell command. */
	while ((RP2350_UART0[0x18 / 4] & (1u << 4)) == 0)
		(void)RP2350_UART0[0];
	rp_usb_cdc_init();
}

#define RP_DMESG_RING 2048
static char rp_dmesg_ring[RP_DMESG_RING];
static size_t rp_dmesg_len;

static int rp_console_channel_ready;

static void
rp_console_wait_usb_ready(void)
{
	if (rp_console_channel_ready)
		return;
	rp_console_channel_ready = 1;
	/* Give an already-enumerating USB host a brief grace period to
	 * configure the CDC interface before the first console byte.  When a
	 * host is present we emit on USB CDC only, keeping rp2350sim's merged
	 * console stream single-channel; hardware without a USB host falls
	 * back to UART0 and still buffers the boot log for a later attach. */
	for (unsigned i = 0; i < 20000 && !rp_usb_cdc_configured(); i++)
		rp_usb_cdc_poll();
}

static void rp2350_putc(int c)
{
	static int dmesg_depth;
	uint32_t spins = 0;

	rp_console_wait_usb_ready();
	rp_usb_cdc_poll();
	if (rp_usb_cdc_configured()) {
		rp_usb_cdc_putc(c);
	} else {
		/* Bounded wait: a misconfigured or absent UART must never
		 * stall early boot before USB enumeration can be serviced. */
		while ((RP2350_UART0[0x18 / 4] & (1u << 5)) != 0 &&
		    spins++ < 100000) {
			rp_usb_cdc_poll();
		}
		if (rp_usb_cdc_configured())
			rp_usb_cdc_putc(c);
		else {
			if (spins < 100000)
				RP2350_UART0[0] = (uint32_t)(c & 0xff);
			rp_usb_cdc_putc(c);
		}
	}
	if (dmesg_depth == 0) {
		dmesg_depth = 1;
		rp_dmesg_ring[rp_dmesg_len % RP_DMESG_RING] = (char)c;
		rp_dmesg_len++;
		dmesg_depth = 0;
	}
}

int
rp_console_dmesg(char *out, size_t cap)
{
	size_t n;

	if (cap == 0)
		return (0);
	if (rp_dmesg_len < RP_DMESG_RING)
		n = rp_dmesg_len;
	else
		n = RP_DMESG_RING;
	if (n >= cap)
		n = cap - 1;
	for (size_t i = 0; i < n; i++) {
		size_t pos = rp_dmesg_len >= RP_DMESG_RING ?
		    (rp_dmesg_len - n + i) % RP_DMESG_RING : i;
		out[i] = rp_dmesg_ring[pos];
	}
	out[n] = '\0';
	return ((int)n);
}

void cnputc(int c)
{
	rp2350_putc(c);
}

void cnputs(const char *s)
{
	while (*s != '\0')
		rp2350_putc((unsigned char)*s++);
}

void cnputsn(const char *s, size_t n)
{
	while (n-- > 0)
		rp2350_putc((unsigned char)*s++);
}

void panic(const char *fmt, ...)
{
	static int panicking;
	va_list ap;

	if (panicking)
		for (;;)
			;
	panicking = 1;
	printf("panic: ");
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	printf("\n");
	for (;;)
		;
}

static void
rp2350_machdep_init(void *dummy __unused)
{
	printf("rp2350: Cortex-M33 machine dependent initialization complete\n");
	printf("rp2350: SysTick 100 Hz kernel clock enabled\n");
}
SYSINIT(rp2350_machdep, SI_SUB_LAST, SI_ORDER_ANY, rp2350_machdep_init, NULL);

int priv_check(struct thread *td, int priv)
{
	(void)td;
	(void)priv;
	return (0);
}

void microuptime(struct timeval *tvp)
{
	if (tvp != NULL)
		bzero(tvp, sizeof(*tvp));
}
