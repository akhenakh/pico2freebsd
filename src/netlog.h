/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Log ring written by the network core and dumped by dmesg on the OS core.
 */
#ifndef PICO2BSD_NETLOG_H
#define PICO2BSD_NETLOG_H

void nlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void netlog_dump(void);

#endif
