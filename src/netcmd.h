/*-
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef PICO2BSD_NETCMD_H
#define PICO2BSD_NETCMD_H

#include <stddef.h>

int netcmd_exec(const char *line, char *out, size_t out_cap,
    size_t *out_len);
void service_net_rpc(void);
void net_pub_update(void);

#endif
