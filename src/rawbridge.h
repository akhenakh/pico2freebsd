/*-
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef PICO2BSD_RAWBRIDGE_H
#define PICO2BSD_RAWBRIDGE_H

#include "rawbridge_abi.h"

void rawbridge_init(void);
void rawbridge_set_ssid(const char *ssid);
void rawbridge_set_ready(void);
void rawbridge_set_wifi_status(int init_rc, int join_rc);
void rawbridge_poll(void);

#endif
