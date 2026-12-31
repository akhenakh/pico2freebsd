/*-
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef PICO2BSD_SHELL_H
#define PICO2BSD_SHELL_H

#include <stddef.h>

void shell_init(void);
void shell_poll(void);
int shell_exec_line(const char *line, char *out, size_t out_cap,
    size_t *out_len);
int shell_net_command(const char *line);
void service_shell_rpc(void);

#endif
