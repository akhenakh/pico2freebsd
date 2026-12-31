/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Renamed entry points for the FreeBSD 15.2 sys/libkern sources linked into
 * the RP2350 port. The prefix avoids colliding with newlib's libc symbols.
 */
#ifndef PICO2BSD_FREEBSD_LIBKERN_H
#define PICO2BSD_FREEBSD_LIBKERN_H

#include <stddef.h>
#include <stdint.h>

int fbsd_ffs(int);
int fbsd_memcmp(const void *, const void *, size_t);
void *fbsd_memchr(const void *, int, size_t);
void *fbsd_memset(void *, int, size_t);
char *fbsd_strchr(const char *, int);
int fbsd_strcmp(const char *, const char *);
char *fbsd_strcpy(char *, const char *);
size_t fbsd_strcspn(const char *, const char *);
size_t fbsd_strlcat(char *, const char *, size_t);
size_t fbsd_strlcpy(char *, const char *, size_t);
size_t fbsd_strlen(const char *);
int fbsd_strncmp(const char *, const char *, size_t);
char *fbsd_strncpy(char *, const char *, size_t);
size_t fbsd_strnlen(const char *, size_t);
char *fbsd_strrchr(const char *, int);
char *fbsd_strsep(char **, const char *);
size_t fbsd_strspn(const char *, const char *);
char *fbsd_strstr(const char *, const char *);

#endif
