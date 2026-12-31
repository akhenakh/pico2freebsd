/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Single-user FreeBSD-style shell for the RP2350 port. Runs on core 0 and
 * exposes a synchronous command executor to the SSH server on core 1.
 */
#include "shell.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pico/stdlib.h"

#include "freebsd_libkern.h"
#include "fs.h"
#include "kernel.h"
#include "mailbox.h"
#include "netcmd.h"
#include "netlog.h"

#define SHELL_LINE_MAX 160
#define SHELL_PROMPT "pico2bsd# "

static char line_buf[SHELL_LINE_MAX];
static size_t line_len;
static bool last_was_cr;
static char sh_cwd[FS_PATH_MAX];

struct capture {
	char *buf;
	size_t cap;
	size_t len;
	bool overflow;
};

static struct capture *active_cap;

static void out_write(const char *s, size_t n)
{
	if (active_cap != NULL) {
		if (active_cap->len + n > active_cap->cap - 1)
			n = active_cap->cap - 1 - active_cap->len;
		if (n > 0) {
			memcpy(active_cap->buf + active_cap->len, s, n);
			active_cap->len += n;
		}
		active_cap->buf[active_cap->len] = '\0';
	} else {
		fwrite(s, 1, n, stdout);
		fflush(stdout);
	}
}

static void out_printf(const char *fmt, ...)
{
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (n > 0) {
		if ((size_t)n >= sizeof(buf))
			n = sizeof(buf) - 1;
		out_write(buf, (size_t)n);
	}
}

static void shell_prompt(void)
{
	if (active_cap == NULL) {
		fputs(SHELL_PROMPT, stdout);
		fflush(stdout);
	}
}

static char *next_token(char **cursor)
{
	char *s = *cursor;
	char *start;

	while (*s == ' ' || *s == '\t')
		s++;
	if (*s == '\0') {
		*cursor = s;
		return NULL;
	}
	if (*s == '"') {
		start = ++s;
		while (*s != '\0' && *s != '"')
			s++;
		if (*s == '"')
			*s++ = '\0';
	} else {
		start = s;
		while (*s != '\0' && *s != ' ' && *s != '\t')
			s++;
		if (*s != '\0')
			*s++ = '\0';
	}
	*cursor = s;
	return start;
}

static void cmd_help(void)
{
	out_printf(
	    "Pico2BSD shell commands:\n"
	    "  help                      show this help\n"
	    "  uname [-a|-s|-n|-r|-m|-v] system identity\n"
	    "  dmesg                     kernel and network logs\n"
	    "  sysctl [name]             kernel/hardware variables\n"
	    "  ifconfig [wlan0]          network interface status\n"
	    "  wifi [status|scan|join SSID [PASS]]\n"
	    "  dhcp [renew]              show or renew DHCP lease\n"
	    "  ping HOST [COUNT]         ICMP echo\n"
	    "  fetch URL / wget URL      HTTP/1.0 GET\n"
	    "  ls [PATH]                 list directory\n"
	    "  cat FILE...               print files\n"
	    "  cd [DIR]                  change directory\n"
	    "  pwd                       print working directory\n"
	    "  mkdir DIR                 create directory\n"
	    "  touch FILE                create empty file\n"
	    "  rm PATH                   remove file or empty directory\n"
	    "  stat PATH                 file status\n"
	    "  df                        filesystem space\n"
	    "  mount                     list filesystems\n"
	    "  echo ARGS [> FILE|>> FILE] print or write to file\n"
	    "  hostname [NAME]           show or set hostname\n"
	    "  uptime                    kernel uptime\n"
	    "  reboot                    restart the board\n"
	    "  clear                     clear the terminal\n");
}

static void cmd_uname(int argc, char **argv)
{
	if (argc == 1) {
		out_printf("%s\n", PICO2BSD_OSNAME);
		return;
	}
	for (int i = 1; i < argc; i++) {
		const char *f = argv[i];
		if (f[0] != '-') {
			out_printf("%s\n", PICO2BSD_OSNAME);
			continue;
		}
		for (const char *p = f + 1; *p != '\0'; p++) {
			switch (*p) {
			case 'a':
				out_printf("%s %s %s %s %s\n",
				    PICO2BSD_OSNAME, kernel_hostname(),
				    PICO2BSD_OSRELEASE, PICO2BSD_BOOTVER,
				    PICO2BSD_MACHINE);
				break;
			case 's':
				out_printf("%s\n", PICO2BSD_OSNAME);
				break;
			case 'n':
				out_printf("%s\n", kernel_hostname());
				break;
			case 'r':
				out_printf("%s\n", PICO2BSD_OSRELEASE);
				break;
			case 'v':
				out_printf("%s %s\n", PICO2BSD_BOOTVER,
				    PICO2BSD_MACHINE);
				break;
			case 'm':
				out_printf("%s\n", PICO2BSD_MACHINE);
				break;
			default:
				break;
			}
		}
	}
}

static void sysctl_print_all(void)
{
	char macstr[18];
	snprintf(macstr, sizeof(macstr), "%02x:%02x:%02x:%02x:%02x:%02x",
	    net_pub.mac[0], net_pub.mac[1], net_pub.mac[2],
	    net_pub.mac[3], net_pub.mac[4], net_pub.mac[5]);
	out_printf("kern.ostype: %s\n", PICO2BSD_OSNAME);
	out_printf("kern.osrelease: %s\n", PICO2BSD_OSRELEASE);
	out_printf("kern.version: %s\n", kernel_version_string());
	out_printf("kern.hostname: %s\n", kernel_hostname());
	out_printf("hw.machine: %s\n", PICO2BSD_MACHINE);
	out_printf("hw.model: Raspberry Pi Pico 2 W (RP2350A)\n");
	out_printf("hw.ncpu: 2\n");
	out_printf("hw.physmem: 532480\n");
	out_printf("hw.flash: 4194304\n");
	out_printf("dev.wifi.mac: %s\n", macstr);
	out_printf("dev.wifi.rssi: %ld\n", (long)net_pub.rssi);
	out_printf("vfs.root: ramfs\n");
}

static void cmd_sysctl(int argc, char **argv)
{
	if (argc < 2) {
		sysctl_print_all();
		return;
	}
	for (int i = 1; i < argc; i++) {
		const char *k = argv[i];
		if (fbsd_strcmp(k, "kern.ostype") == 0)
			out_printf("%s\n", PICO2BSD_OSNAME);
		else if (fbsd_strcmp(k, "kern.osrelease") == 0)
			out_printf("%s\n", PICO2BSD_OSRELEASE);
		else if (fbsd_strcmp(k, "kern.version") == 0)
			out_printf("%s\n", kernel_version_string());
		else if (fbsd_strcmp(k, "kern.hostname") == 0)
			out_printf("%s\n", kernel_hostname());
		else if (fbsd_strcmp(k, "hw.machine") == 0)
			out_printf("%s\n", PICO2BSD_MACHINE);
		else if (fbsd_strcmp(k, "hw.ncpu") == 0)
			out_printf("2\n");
		else if (fbsd_strcmp(k, "hw.physmem") == 0)
			out_printf("532480\n");
		else if (fbsd_strcmp(k, "dev.wifi.mac") == 0)
			out_printf("%02x:%02x:%02x:%02x:%02x:%02x\n",
			    net_pub.mac[0], net_pub.mac[1], net_pub.mac[2],
			    net_pub.mac[3], net_pub.mac[4], net_pub.mac[5]);
		else if (fbsd_strcmp(k, "vfs.root") == 0)
			out_printf("ramfs\n");
		else
			out_printf("%s: unknown OID\n", k);
	}
}

/* ---- filesystem commands ---- */

static void ls_cb(const char *name, enum fs_type type, uint32_t size,
    void *arg)
{
	(void)arg;
	out_printf("%c %6u %s\n", type == FS_TYPE_DIR ? 'd' : '-',
	    (unsigned)size, name);
}

static void cmd_ls(int argc, char **argv)
{
	const char *path = argc >= 2 ? argv[1] : ".";
	int rc = fs_list(sh_cwd, path, ls_cb, NULL);
	if (rc == FS_LIST_NOENT)
		out_printf("ls: %s: no such file or directory\n", path);
	else if (rc == FS_LIST_NOTDIR)
		out_printf("ls: %s: not a directory\n", path);
}

static void cmd_cat(int argc, char **argv)
{
	if (argc < 2) {
		out_printf("usage: cat FILE...\n");
		return;
	}
	char buf[256];
	for (int i = 1; i < argc; i++) {
		size_t offset = 0, total = 0;
		for (;;) {
			size_t got = 0;
			if (fs_read_at(sh_cwd, argv[i], offset, buf,
			    sizeof(buf), &got, &total) != 0) {
				out_printf("cat: %s: no such file\n", argv[i]);
				break;
			}
			if (got == 0)
				break;
			out_write(buf, got);
			offset += got;
			if (offset >= total)
				break;
		}
	}
}

static void cmd_cd(int argc, char **argv)
{
	const char *path = argc >= 2 ? argv[1] : "/root";
	char next[FS_PATH_MAX];
	if (fs_chdir(sh_cwd, path, next, sizeof(next)) != 0) {
		out_printf("cd: %s: no such directory\n", path);
		return;
	}
	fbsd_strlcpy(sh_cwd, next, sizeof(sh_cwd));
}

static void cmd_mkdir(int argc, char **argv)
{
	if (argc < 2) {
		out_printf("usage: mkdir DIR\n");
		return;
	}
	for (int i = 1; i < argc; i++) {
		if (fs_mkdir(sh_cwd, argv[i]) != 0)
			out_printf("mkdir: %s: failed\n", argv[i]);
	}
}

static void cmd_rm(int argc, char **argv)
{
	if (argc < 2) {
		out_printf("usage: rm PATH...\n");
		return;
	}
	for (int i = 1; i < argc; i++) {
		if (fs_unlink(sh_cwd, argv[i]) != 0)
			out_printf("rm: %s: failed\n", argv[i]);
	}
}

static void cmd_touch(int argc, char **argv)
{
	if (argc < 2) {
		out_printf("usage: touch FILE\n");
		return;
	}
	for (int i = 1; i < argc; i++) {
		if (fs_create(sh_cwd, argv[i]) != 0)
			out_printf("touch: %s: failed\n", argv[i]);
	}
}

static void cmd_stat(int argc, char **argv)
{
	if (argc < 2) {
		out_printf("usage: stat PATH\n");
		return;
	}
	int node = fs_lookup(sh_cwd, argv[1]);
	if (node < 0) {
		out_printf("stat: %s: no such file\n", argv[1]);
		return;
	}
	char norm[FS_PATH_MAX];
	fs_normalize(sh_cwd, argv[1], norm, sizeof(norm));
	enum fs_type type = fs_type_of(node);
	out_printf("file: %s\n", norm);
	out_printf("type: %s\n",
	    type == FS_TYPE_DIR ? "directory" : "regular file");
	out_printf("size: %u\n", (unsigned)fs_size_of(node));
}

static void cmd_df(void)
{
	size_t used = 0, total = 0;
	int nodes = 0;
	fs_stats(&used, &total, &nodes);
	out_printf("Filesystem  1K-blocks Used Avail Capacity Mounted on\n");
	out_printf("ramfs %12u %4u %5u   %3u%% /\n",
	    (unsigned)(total / 1024), (unsigned)(used / 1024),
	    (unsigned)((total - used) / 1024),
	    total ? (unsigned)(used * 100 / total) : 0);
	out_printf("nodes: %d/%d\n", nodes, FS_MAX_NODES);
}

static void cmd_mount(void)
{
	out_printf("ramfs on / type ramfs (rw,size=%u)\n", FS_DATA_POOL);
}

static void cmd_echo(int argc, char **argv)
{
	for (int i = 1; i < argc; i++)
		out_printf("%s%s", argv[i], i + 1 < argc ? " " : "");
	out_printf("\n");
}

/* ---- command dispatch ---- */

static int dispatch(char *line)
{
	char orig[MB_MAX_CMD];
	fbsd_strlcpy(orig, line, sizeof(orig));
	char *cursor = line;
	char *argv[12];
	int argc = 0;

	while (argc < (int)(sizeof(argv) / sizeof(argv[0]))) {
		char *tok = next_token(&cursor);
		if (tok == NULL)
			break;
		argv[argc++] = tok;
	}
	if (argc == 0)
		return 0;

	const char *cmd = argv[0];
	if (fbsd_strcmp(cmd, "help") == 0)
		cmd_help();
	else if (fbsd_strcmp(cmd, "uname") == 0)
		cmd_uname(argc, argv);
	else if (fbsd_strcmp(cmd, "dmesg") == 0) {
		klog_dump();
		netlog_dump();
	} else if (fbsd_strcmp(cmd, "sysctl") == 0)
		cmd_sysctl(argc, argv);
	else if (fbsd_strcmp(cmd, "ls") == 0)
		cmd_ls(argc, argv);
	else if (fbsd_strcmp(cmd, "cat") == 0)
		cmd_cat(argc, argv);
	else if (fbsd_strcmp(cmd, "cd") == 0)
		cmd_cd(argc, argv);
	else if (fbsd_strcmp(cmd, "pwd") == 0)
		out_printf("%s\n", sh_cwd);
	else if (fbsd_strcmp(cmd, "mkdir") == 0)
		cmd_mkdir(argc, argv);
	else if (fbsd_strcmp(cmd, "rmdir") == 0 ||
	    fbsd_strcmp(cmd, "rm") == 0)
		cmd_rm(argc, argv);
	else if (fbsd_strcmp(cmd, "touch") == 0)
		cmd_touch(argc, argv);
	else if (fbsd_strcmp(cmd, "stat") == 0)
		cmd_stat(argc, argv);
	else if (fbsd_strcmp(cmd, "df") == 0)
		cmd_df();
	else if (fbsd_strcmp(cmd, "mount") == 0)
		cmd_mount();
	else if (fbsd_strcmp(cmd, "echo") == 0)
		cmd_echo(argc, argv);
	else if (fbsd_strcmp(cmd, "hostname") == 0) {
		if (argc >= 2) {
			kernel_set_hostname(argv[1]);
			fs_write(sh_cwd, "/etc/hostname", argv[1],
			    strlen(argv[1]), false);
		}
		out_printf("%s\n", kernel_hostname());
	} else if (fbsd_strcmp(cmd, "uptime") == 0) {
		uint32_t ms = kernel_uptime_ms();
		out_printf("up %lu.%02lu seconds\n",
		    (unsigned long)(ms / 1000),
		    (unsigned long)((ms % 1000) / 10));
	} else if (fbsd_strcmp(cmd, "reboot") == 0) {
		kernel_reboot();
	} else if (fbsd_strcmp(cmd, "clear") == 0) {
		out_printf("\033[2J\033[H");
	} else if (fbsd_strcmp(cmd, "version") == 0) {
		out_printf("%s\n", kernel_version_string());
	} else if (fbsd_strcmp(cmd, "ifconfig") == 0 ||
	    fbsd_strcmp(cmd, "wifi") == 0 ||
	    fbsd_strcmp(cmd, "dhcp") == 0 ||
	    fbsd_strcmp(cmd, "ping") == 0 ||
	    fbsd_strcmp(cmd, "fetch") == 0 ||
	    fbsd_strcmp(cmd, "wget") == 0) {
		return shell_net_command(orig);
	} else {
		out_printf("%s: command not found\n", cmd);
		return 1;
	}
	return 0;
}

/* Strip an unquoted redirection suffix: cmd > file / cmd >> file. */
static bool split_redirect(const char *line, char *cmd, size_t cmd_cap,
    char *target, size_t target_cap, bool *append)
{
	bool in_quote = false;
	for (size_t i = 0; line[i] != '\0'; i++) {
		if (line[i] == '"')
			in_quote = !in_quote;
		if (in_quote || line[i] != '>')
			continue;
		bool app = (line[i + 1] == '>');
		size_t cut = i;
		size_t pos = i + (app ? 2 : 1);
		while (line[pos] == ' ' || line[pos] == '\t')
			pos++;
		size_t tlen = 0;
		if (line[pos] == '"') {
			pos++;
			while (line[pos] != '\0' && line[pos] != '"') {
				if (tlen + 1 < target_cap)
					target[tlen++] = line[pos];
				pos++;
			}
		} else {
			while (line[pos] != '\0' && line[pos] != ' ' &&
			    line[pos] != '\t') {
				if (tlen + 1 < target_cap)
					target[tlen++] = line[pos];
				pos++;
			}
		}
		target[tlen] = '\0';
		while (cut > 0 && (line[cut - 1] == ' ' ||
		    line[cut - 1] == '\t'))
			cut--;
		if (cut >= cmd_cap)
			cut = cmd_cap - 1;
		memcpy(cmd, line, cut);
		cmd[cut] = '\0';
		*append = app;
		return target[0] != '\0';
	}
	fbsd_strlcpy(cmd, line, cmd_cap);
	target[0] = '\0';
	return false;
}

static int exec_line(char *line)
{
	char cmd[MB_MAX_CMD];
	char target[FS_PATH_MAX];
	bool append = false;

	if (split_redirect(line, cmd, sizeof(cmd), target, sizeof(target),
	    &append)) {
		static char redir_buf[1024];
		struct capture red = {
			.buf = redir_buf,
			.cap = sizeof(redir_buf),
			.len = 0,
		};
		struct capture *old = active_cap;
		active_cap = &red;
		redir_buf[0] = '\0';
		int rc = dispatch(cmd);
		active_cap = old;
		if (fs_write(sh_cwd, target, redir_buf, red.len,
		    append) != 0)
			out_printf("sh: %s: write failed\n", target);
		return rc;
	}
	return dispatch(cmd);
}

int shell_exec_line(const char *line, char *out, size_t out_cap,
    size_t *out_len)
{
	struct capture cap = {
		.buf = out,
		.cap = out_cap,
		.len = 0,
	};
	struct capture *old = active_cap;
	char buf[MB_MAX_CMD];

	if (out != NULL && out_cap > 0) {
		out[0] = '\0';
		active_cap = &cap;
	}
	fbsd_strlcpy(buf, line != NULL ? line : "", sizeof(buf));
	int rc = exec_line(buf);
	if (out != NULL && out_cap > 0) {
		out[cap.len] = '\0';
		if (out_len != NULL)
			*out_len = cap.len;
		active_cap = old;
	} else if (out_len != NULL) {
		*out_len = 0;
	}
	return rc;
}

int shell_net_command(const char *line)
{
	static char buf[MB_MAX_OUT];
	mb_submit(&mb_net_req, line);
	uint32_t start = to_ms_since_boot(get_absolute_time());
	for (;;) {
		size_t len = 0;
		int rc;
		if (mb_take(&mb_net_req, buf, sizeof(buf), &len, &rc)) {
			out_write(buf, len);
			return rc;
		}
		if (to_ms_since_boot(get_absolute_time()) - start > 30000) {
			out_printf("net: timeout\n");
			return 1;
		}
		sleep_ms(1);
	}
}

/* ---- local USB CDC shell ---- */

static void handle_line(void)
{
	putchar('\n');
	line_buf[line_len] = '\0';
	if (line_len > 0) {
		struct capture *old = active_cap;
		active_cap = NULL;
		char buf[MB_MAX_CMD];
		fbsd_strlcpy(buf, line_buf, sizeof(buf));
		exec_line(buf);
		active_cap = old;
	}
	line_len = 0;
	shell_prompt();
}

void shell_init(void)
{
	line_len = 0;
	last_was_cr = false;
	fbsd_strlcpy(sh_cwd, fs_cwd_default(), sizeof(sh_cwd));
	shell_prompt();
}

void service_shell_rpc(void)
{
	static char cmd[MB_MAX_CMD];
	if (!mb_begin(&mb_shell_req, cmd, sizeof(cmd)))
		return;
	size_t len = 0;
	int rc = shell_exec_line(cmd, mb_shell_req.out,
	    sizeof(mb_shell_req.out), &len);
	mb_finish(&mb_shell_req, rc, len);
}

void shell_poll(void)
{
	for (;;) {
		int c = getchar_timeout_us(0);
		if (c == PICO_ERROR_TIMEOUT)
			break;
		if (c == '\n' && last_was_cr) {
			last_was_cr = false;
			continue;
		}
		last_was_cr = (c == '\r');
		if (c == '\r' || c == '\n') {
			handle_line();
			continue;
		}
		if (c == 0x7f || c == '\b') {
			if (line_len > 0) {
				line_len--;
				fputs("\b \b", stdout);
				fflush(stdout);
			}
			continue;
		}
		if (c >= 0x20 && c < 0x7f && line_len < SHELL_LINE_MAX - 1) {
			line_buf[line_len++] = (char)c;
			putchar(c);
			fflush(stdout);
		}
	}
}
