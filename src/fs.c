/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Simple ramfs-style filesystem for the FreeBSD/RP2350 port.
 */
#include "fs.h"

#include <stdio.h>
#include <string.h>

#include "freebsd_libkern.h"

struct fs_node {
	bool used;
	enum fs_type type;
	char name[FS_MAX_NAME + 1];
	int parent;
	int first_child;
	int next_sibling;
	uint32_t size;
	uint32_t data_off;
};

static struct fs_node nodes[FS_MAX_NODES];
static uint8_t data_pool[FS_DATA_POOL];
static size_t data_used;

static void fs_clear(void)
{
	memset(nodes, 0, sizeof(nodes));
	memset(data_pool, 0, sizeof(data_pool));
	data_used = 0;
	for (int i = 0; i < FS_MAX_NODES; i++)
		nodes[i].parent = -1;
}

static int fs_alloc_node(enum fs_type type, const char *name, int parent)
{
	for (int i = 0; i < FS_MAX_NODES; i++) {
		if (!nodes[i].used) {
			nodes[i].used = true;
			nodes[i].type = type;
			fbsd_strlcpy(nodes[i].name, name,
			    sizeof(nodes[i].name));
			nodes[i].parent = parent;
			nodes[i].first_child = -1;
			nodes[i].next_sibling = -1;
			nodes[i].size = 0;
			nodes[i].data_off = 0;
			return i;
		}
	}
	return -1;
}

static void fs_link_child(int parent, int child)
{
	nodes[child].next_sibling = nodes[parent].first_child;
	nodes[parent].first_child = child;
}

static int fs_find_child(int parent, const char *name)
{
	for (int i = nodes[parent].first_child; i >= 0;
	    i = nodes[i].next_sibling) {
		if (fbsd_strcmp(nodes[i].name, name) == 0)
			return i;
	}
	return -1;
}

int fs_lookup(const char *cwd, const char *path)
{
	char norm[FS_PATH_MAX];
	int cur = 0;

	if (fs_normalize(cwd, path, norm, sizeof(norm)) != 0)
		return -1;
	if (norm[0] == '/' && norm[1] == '\0')
		return 0;
	const char *p = norm;
	if (*p == '/')
		p++;
	while (*p != '\0') {
		char part[FS_MAX_NAME + 1];
		size_t n = 0;
		while (*p != '\0' && *p != '/') {
			if (n >= FS_MAX_NAME)
				return -1;
			part[n++] = *p++;
		}
		part[n] = '\0';
		while (*p == '/')
			p++;
		if (nodes[cur].type != FS_TYPE_DIR)
			return -1;
		cur = fs_find_child(cur, part);
		if (cur < 0)
			return -1;
	}
	return cur;
}

enum fs_type fs_type_of(int node)
{
	if (node < 0 || node >= FS_MAX_NODES || !nodes[node].used)
		return FS_TYPE_NONE;
	return nodes[node].type;
}

uint32_t fs_size_of(int node)
{
	if (node < 0 || node >= FS_MAX_NODES || !nodes[node].used)
		return 0;
	return nodes[node].size;
}

static int fs_parent_and_name(const char *cwd, const char *path,
    char *parent_path, size_t parent_cap, char *name, size_t name_cap,
    int *parent_out)
{
	char norm[FS_PATH_MAX];
	if (fs_normalize(cwd, path, norm, sizeof(norm)) != 0)
		return -1;
	if (fbsd_strcmp(norm, "/") == 0)
		return -1;
	char *slash = fbsd_strrchr(norm, '/');
	if (slash == NULL)
		return -1;
	const char *base = slash + 1;
	if (base[0] == '\0')
		return -1;
	if (fbsd_strlen(base) >= name_cap)
		return -1;
	fbsd_strlcpy(name, base, name_cap);
	if (slash == norm) {
		fbsd_strlcpy(parent_path, "/", parent_cap);
	} else {
		*slash = '\0';
		fbsd_strlcpy(parent_path, norm, parent_cap);
	}
	int parent = fs_lookup("/", parent_path);
	if (parent < 0 || nodes[parent].type != FS_TYPE_DIR)
		return -1;
	*parent_out = parent;
	return 0;
}

int fs_normalize(const char *cwd, const char *path, char *out, size_t out_cap)
{
	char tmp[FS_PATH_MAX];
	char *parts[16];
	int nparts = 0;
	const char *base = cwd;

	if (out_cap < 2)
		return -1;
	if (path == NULL || path[0] == '\0') {
		fbsd_strlcpy(out, base != NULL && base[0] ? base : "/", out_cap);
		return 0;
	}
	if (path[0] == '/')
		base = "/";
	char joined[FS_PATH_MAX];
	if (base == NULL || base[0] == '\0')
		base = "/";
	if (fbsd_strcmp(base, "/") == 0)
		snprintf(joined, sizeof(joined), "/%s", path);
	else
		snprintf(joined, sizeof(joined), "%s/%s", base, path);

	fbsd_strlcpy(tmp, joined, sizeof(tmp));
	char *p = tmp;
	while (*p != '\0') {
		while (*p == '/')
			p++;
		if (*p == '\0')
			break;
		char *start = p;
		while (*p != '\0' && *p != '/')
			p++;
		if (*p == '/')
			*p++ = '\0';
		if (fbsd_strcmp(start, ".") == 0 || start[0] == '\0')
			continue;
		if (fbsd_strcmp(start, "..") == 0) {
			if (nparts > 0)
				nparts--;
			continue;
		}
		if (nparts >= (int)(sizeof(parts) / sizeof(parts[0])))
			return -1;
		parts[nparts++] = start;
	}
	if (nparts == 0) {
		if (out_cap < 2)
			return -1;
		out[0] = '/';
		out[1] = '\0';
		return 0;
	}
	size_t len = 0;
	out[len++] = '/';
	for (int i = 0; i < nparts; i++) {
		size_t n = fbsd_strlen(parts[i]);
		if (len + n + (i + 1 < nparts ? 1 : 0) + 1 > out_cap)
			return -1;
		memcpy(out + len, parts[i], n);
		len += n;
		if (i + 1 < nparts)
			out[len++] = '/';
	}
	out[len] = '\0';
	return 0;
}

int fs_mkdir(const char *cwd, const char *path)
{
	char parent_path[FS_PATH_MAX], name[FS_MAX_NAME + 1];
	int parent;

	if (fs_parent_and_name(cwd, path, parent_path, sizeof(parent_path),
	    name, sizeof(name), &parent) != 0)
		return -1;
	if (fs_find_child(parent, name) >= 0)
		return -1;
	int node = fs_alloc_node(FS_TYPE_DIR, name, parent);
	if (node < 0)
		return -1;
	fs_link_child(parent, node);
	return 0;
}

int fs_create(const char *cwd, const char *path)
{
	char parent_path[FS_PATH_MAX], name[FS_MAX_NAME + 1];
	int parent;

	if (fs_parent_and_name(cwd, path, parent_path, sizeof(parent_path),
	    name, sizeof(name), &parent) != 0)
		return -1;
	int existing = fs_find_child(parent, name);
	if (existing >= 0)
		return nodes[existing].type == FS_TYPE_FILE ? 0 : -1;
	int node = fs_alloc_node(FS_TYPE_FILE, name, parent);
	if (node < 0)
		return -1;
	fs_link_child(parent, node);
	return 0;
}

int fs_write(const char *cwd, const char *path, const void *data, size_t len,
    bool append)
{
	char parent_path[FS_PATH_MAX], name[FS_MAX_NAME + 1];
	int parent;

	if (fs_parent_and_name(cwd, path, parent_path, sizeof(parent_path),
	    name, sizeof(name), &parent) != 0)
		return -1;
	int node = fs_find_child(parent, name);
	if (node < 0) {
		node = fs_alloc_node(FS_TYPE_FILE, name, parent);
		if (node < 0)
			return -1;
		fs_link_child(parent, node);
	} else if (nodes[node].type != FS_TYPE_FILE) {
		return -1;
	}
	size_t old_len = append ? nodes[node].size : 0;
	if (old_len > 0 && nodes[node].data_off + old_len > FS_DATA_POOL)
		return -1;
	if (data_used + old_len + len > FS_DATA_POOL)
		return -1;
	uint32_t off = (uint32_t)data_used;
	if (old_len > 0)
		memcpy(data_pool + off, data_pool + nodes[node].data_off,
		    old_len);
	if (len > 0)
		memcpy(data_pool + off + old_len, data, len);
	data_used += old_len + len;
	nodes[node].data_off = off;
	nodes[node].size = (uint32_t)(old_len + len);
	return 0;
}

int fs_read_at(const char *cwd, const char *path, size_t offset, void *buf,
    size_t cap, size_t *got, size_t *total)
{
	int node = fs_lookup(cwd, path);
	if (node < 0 || nodes[node].type != FS_TYPE_FILE)
		return -1;
	if (total != NULL)
		*total = nodes[node].size;
	size_t n = 0;
	if (offset < nodes[node].size) {
		n = nodes[node].size - offset;
		if (n > cap)
			n = cap;
		memcpy(buf, data_pool + nodes[node].data_off + offset, n);
	}
	if (got != NULL)
		*got = n;
	return 0;
}

int fs_unlink(const char *cwd, const char *path)
{
	char parent_path[FS_PATH_MAX], name[FS_MAX_NAME + 1];
	int parent;

	if (fs_parent_and_name(cwd, path, parent_path, sizeof(parent_path),
	    name, sizeof(name), &parent) != 0)
		return -1;
	int node = fs_find_child(parent, name);
	if (node < 0)
		return -1;
	if (nodes[node].type == FS_TYPE_DIR && nodes[node].first_child >= 0)
		return -1;
	int *link = &nodes[parent].first_child;
	while (*link >= 0) {
		if (*link == node) {
			*link = nodes[node].next_sibling;
			break;
		}
		link = &nodes[*link].next_sibling;
	}
	nodes[node].used = false;
	return 0;
}

int fs_list(const char *cwd, const char *path, fs_list_cb cb, void *arg)
{
	int node = fs_lookup(cwd, path != NULL && path[0] != '\0' ? path : ".");
	if (node < 0)
		return FS_LIST_NOENT;
	if (nodes[node].type != FS_TYPE_DIR)
		return FS_LIST_NOTDIR;
	for (int i = nodes[node].first_child; i >= 0;
	    i = nodes[i].next_sibling) {
		cb(nodes[i].name, nodes[i].type, nodes[i].size, arg);
	}
	return FS_LIST_OK;
}

int fs_chdir(const char *cwd, const char *path, char *out, size_t out_cap)
{
	char norm[FS_PATH_MAX];
	if (fs_normalize(cwd, path, norm, sizeof(norm)) != 0)
		return -1;
	int node = fs_lookup("/", norm);
	if (node < 0 || nodes[node].type != FS_TYPE_DIR)
		return -1;
	fbsd_strlcpy(out, norm, out_cap);
	return 0;
}

void fs_stats(size_t *used, size_t *total, int *nodes_used)
{
	if (used != NULL)
		*used = data_used;
	if (total != NULL)
		*total = FS_DATA_POOL;
	if (nodes_used != NULL) {
		int n = 0;
		for (int i = 0; i < FS_MAX_NODES; i++)
			if (nodes[i].used)
				n++;
		*nodes_used = n;
	}
}

const char *fs_cwd_default(void)
{
	return "/root";
}

void fs_init(void)
{
	fs_clear();
	int root = fs_alloc_node(FS_TYPE_DIR, "/", -1);
	(void)root;
	fs_mkdir("/", "/etc");
	fs_mkdir("/", "/root");
	fs_mkdir("/", "/tmp");
	fs_mkdir("/", "/bin");
	fs_mkdir("/", "/var");
	fs_mkdir("/", "/var/log");

	const char motd[] =
	    "FreeBSD/RP2350 (Pico2BSD) 0.2\n"
	    "Welcome to the FreeBSD-derived RP2350 port.\n"
	    "Try: help, ls, cat /etc/motd, uname -a\n";
	fs_create("/", "/etc/motd");
	fs_write("/", "/etc/motd", motd, sizeof(motd) - 1, false);

	const char passwd[] =
	    "root:freebsd:0:0:root:/root:/bin/sh\n"
	    "nobody:*:65534:65534:unprivileged:/nonexistent:/bin/false\n";
	fs_create("/", "/etc/passwd");
	fs_write("/", "/etc/passwd", passwd, sizeof(passwd) - 1, false);

	const char hostname[] = "pico2\n";
	fs_create("/", "/etc/hostname");
	fs_write("/", "/etc/hostname", hostname, sizeof(hostname) - 1, false);

	const char profile[] =
	    "# ~/.profile\n"
	    "export PS1='pico2bsd# '\n";
	fs_create("/", "/root/.profile");
	fs_write("/", "/root/.profile", profile, sizeof(profile) - 1, false);
}
