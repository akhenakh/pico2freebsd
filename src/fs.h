/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Simple in-memory filesystem for the FreeBSD/RP2350 port.
 */
#ifndef PICO2BSD_FS_H
#define PICO2BSD_FS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FS_PATH_MAX     128
#define FS_MAX_NODES    64
#define FS_MAX_NAME     31
#define FS_DATA_POOL    (32 * 1024)

enum fs_type {
	FS_TYPE_NONE = 0,
	FS_TYPE_FILE = 1,
	FS_TYPE_DIR = 2,
};

enum fs_list_result {
	FS_LIST_OK = 0,
	FS_LIST_NOTDIR = -1,
	FS_LIST_NOENT = -2,
};

typedef void (*fs_list_cb)(const char *name, enum fs_type type,
    uint32_t size, void *arg);

void fs_init(void);
const char *fs_cwd_default(void);
int fs_lookup(const char *cwd, const char *path);
enum fs_type fs_type_of(int node);
uint32_t fs_size_of(int node);
int fs_mkdir(const char *cwd, const char *path);
int fs_create(const char *cwd, const char *path);
int fs_write(const char *cwd, const char *path, const void *data, size_t len,
    bool append);
int fs_read_at(const char *cwd, const char *path, size_t offset, void *buf,
    size_t cap, size_t *got, size_t *total);
int fs_unlink(const char *cwd, const char *path);
int fs_list(const char *cwd, const char *path, fs_list_cb cb, void *arg);
int fs_chdir(const char *cwd, const char *path, char *out, size_t out_cap);
int fs_normalize(const char *cwd, const char *path, char *out, size_t out_cap);
void fs_stats(size_t *used, size_t *total, int *nodes_used);

#endif
