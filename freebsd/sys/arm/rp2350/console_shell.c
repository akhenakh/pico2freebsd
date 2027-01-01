/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Interactive /dev/console shell for FreeBSD/RP2350.  Runs as a kernel
 * thread polling the shared UART0/USB CDC console input ring and dispatching
 * commands through the same VFS/network shell engine used by sshd.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/kthread.h>
#include <sys/proc.h>

#include "shell.h"

extern int rp_console_getc(char *out);
extern void cnputc(int c);
extern void cnputs(const char *s);

#define	CONSOLE_SHELL_LINE_MAX	RP_SHELL_LINE_MAX

static struct rp_shell_ctx console_shell_ctx;
static char console_shell_line[CONSOLE_SHELL_LINE_MAX];
static char console_shell_out[RP_SHELL_OUT_MAX];
static int console_shell_chan;

static void
console_shell_puts(const char *s)
{
	for (; *s != '\0'; s++) {
		if (*s == '\n')
			cnputc('\r');
		cnputc((unsigned char)*s);
	}
}

static void
console_shell_prompt(void)
{
	cnputs("pico2bsd# ");
}

static void
rp_console_shell_thread(void *arg __unused)
{
	char c;
	size_t line_len = 0;
	int skip_lf = 0;

	curthread->td_ucred = thread0.td_ucred;
	curthread->td_realucred = thread0.td_realucred;
	console_shell_puts("\r\n");
	console_shell_prompt();
	for (;;) {
		if (!rp_console_getc(&c)) {
			tsleep(&console_shell_chan, PNOLOCK, "conrd", 1);
			continue;
		}
		if (c == '\n' && skip_lf) {
			skip_lf = 0;
			continue;
		}
		skip_lf = 0;
		if (c == '\r' || c == '\n') {
			if (c == '\r')
				skip_lf = 1;
			cnputs("\r\n");
			console_shell_line[line_len] = '\0';
			if (line_len > 0) {
				if (strcmp(console_shell_line, "exit") == 0 ||
				    strcmp(console_shell_line, "logout") == 0) {
					console_shell_puts(
					    "console shell stays active\n");
				} else {
					size_t out_len = 0;

					(void)rp_shell_exec(&console_shell_ctx,
					    console_shell_line,
					    console_shell_out,
					    sizeof(console_shell_out),
					    &out_len);
					if (out_len > 0) {
						console_shell_out[out_len] = '\0';
						console_shell_puts(
						    console_shell_out);
					}
				}
			}
			line_len = 0;
			console_shell_prompt();
			continue;
		}
		if (c == 0x7f || c == '\b') {
			if (line_len > 0) {
				line_len--;
				cnputs("\b \b");
			}
			continue;
		}
		if (c == 0x03) {
			line_len = 0;
			cnputs("^C\r\n");
			console_shell_prompt();
			continue;
		}
		if (c >= 0x20 && c < 0x7f &&
		    line_len < sizeof(console_shell_line) - 1) {
			console_shell_line[line_len++] = c;
			cnputc((unsigned char)c);
		}
	}
}

static void
rp_console_shell_start(void *dummy __unused)
{
	if (kthread_add(rp_console_shell_thread, NULL, NULL, NULL, 0, 0,
	    "console") != 0)
		printf("rp2350: console shell: kthread_add failed\n");
}

SYSINIT(rp2350_console_shell_start, SI_SUB_LAST, SI_ORDER_EIGHTH,
    rp_console_shell_start, NULL);
