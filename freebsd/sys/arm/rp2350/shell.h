/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Shared FreeBSD/RP2350 shell command engine used by both the kernel SSH-2
 * daemon and the interactive /dev/console shell.
 */
#ifndef _RP2350_SHELL_H_
#define _RP2350_SHELL_H_

#include <stddef.h>

#define	RP_SHELL_CMD_MAX	256
#define	RP_SHELL_LINE_MAX	256
#define	RP_SHELL_OUT_MAX	1024

/* Per-caller scratch buffers keep shell state off the small 4 KiB kernel
 * thread stacks and let SSH and console shells run independently. */
struct rp_shell_ctx {
	char	one[RP_SHELL_CMD_MAX];
	char	data[512];
	char	path[128];
	char	line2[320];	/* interactive echo/ifconfig line scratch */
};

/* Execute one or more ';'-separated commands, appending output to out.
 * Returns the status of the last failing command (0 if all succeeded). */
int	rp_shell_exec(struct rp_shell_ctx *ctx, const char *cmd, char *out,
	    size_t cap, size_t *out_len);

#endif /* _RP2350_SHELL_H_ */
