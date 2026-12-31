/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * FreeBSD/RP2350 (Cortex-M33) machine-dependent layer, milestone M1:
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

void rp2350_console_init(void)
{
	/* Release UART0, IO_BANK0 and PADS_BANK0 resets via RESETS_RESET_CLR. */
	RP2350_RESETS[0x3000 / 4] = (1u << 26) | (1u << 6) | (1u << 9);
	/* GP0 = UART0 TX, GP1 = UART0 RX, function 2. */
	RP2350_IO_BANK0[0x04 / 4] = 2;
	RP2350_IO_BANK0[0x0c / 4] = 2;
	RP2350_PADS_BANK0[0x04 / 4] = 0x56;
	RP2350_PADS_BANK0[0x0c / 4] = 0x56;
	/* Enable UART, TX and RX (baud defaults are fine at 115200). */
	RP2350_UART0[0x30 / 4] |= (1u << 0) | (1u << 8) | (1u << 9);
}

static void rp2350_putc(int c)
{
	while (RP2350_UART0[0x18 / 4] & (1u << 5))
		;
	RP2350_UART0[0] = (uint32_t)(c & 0xff);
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
rp2350_m1_init(void *dummy __unused)
{
	printf("rp2350: Cortex-M33 machine layer ready (M1 SYSINIT)\n");
}
SYSINIT(rp2350_m1, SI_SUB_LAST, SI_ORDER_ANY, rp2350_m1_init, NULL);

void critical_enter_KBI(void)
{
}

void critical_exit_KBI(void)
{
}

void spinlock_enter(void)
{
}

void spinlock_exit(void)
{
}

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
