/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Tiny FreeBSD-ABI Thumb userland loaded by the RP2350 kernel from a flat
 * image at 0x20060000.  It exercises open/read/write/close/getdirentries
 * against the kernel's FreeBSD vnode ramfs.
 */
typedef unsigned int u32;
typedef unsigned long usize;
typedef unsigned long long u64;
typedef long long i64;

extern long user_syscall(long num, long a1, long a2, long a3, long a4);

#define SYS_exit		1
#define SYS_fork		2
#define SYS_read		3
#define SYS_write		4
#define SYS_open		5
#define SYS_close		6
#define SYS_wait4		7
#define SYS_getpid		20
#define SYS_getppid		39
#define SYS_getuid		24
#define SYS_geteuid		25
#define SYS_getppid		39
#define SYS_execve		59
#define SYS_kill		37
#define SYS_sigaction		416
#define SYS_fstatat		552
#define SYS_lseek		478
#define SYS_fstat		551
#define SYS_unlink		10
#define SYS_mkdir		136
#define SYS_getdirentries	554

#define O_RDONLY	0x0000
#define O_WRONLY	0x0001
#define O_RDWR		0x0002
#define O_CREAT		0x0200
#define O_TRUNC		0x0400
#define O_DIRECTORY	0x00020000

struct dirent {
	u64 d_fileno;
	i64 d_off;
	unsigned short d_reclen;
	unsigned char d_type;
	unsigned char d_pad0;
	unsigned short d_namlen;
	unsigned short d_pad1;
	char d_name[256];
};

static long
sys_write(int fd, const void *buf, usize n)
{
	return (user_syscall(SYS_write, fd, (long)buf, (long)n, 0));
}

static long
sys_read(int fd, void *buf, usize n)
{
	return (user_syscall(SYS_read, fd, (long)buf, (long)n, 0));
}

static long
sys_open(const char *path, int flags, int mode)
{
	return (user_syscall(SYS_open, (long)path, flags, mode, 0));
}

static long
sys_close(int fd)
{
	return (user_syscall(SYS_close, fd, 0, 0, 0));
}

static long
sys_getdirentries(int fd, void *buf, usize n, long *basep)
{
	return (user_syscall(SYS_getdirentries, fd, (long)buf, (long)n,
	    (long)basep));
}

static long
sys_mkdir(const char *path)
{
	return (user_syscall(SYS_mkdir, (long)path, 0, 0, 0));
}

static long
sys_unlink(const char *path)
{
	return (user_syscall(SYS_unlink, (long)path, 0, 0, 0));
}

static long
sys_fstatat(long dirfd, const char *path, void *buf)
{
	return (user_syscall(SYS_fstatat, dirfd, (long)path, (long)buf, 0));
}

static long
sys_kill(long pid, int sig)
{
	return (user_syscall(SYS_kill, pid, sig, 0, 0));
}

struct u_sigaction {
	void (*handler)(int);
	int flags;
	u32 mask[4];
};

static long
sys_sigaction(int sig, struct u_sigaction *act, struct u_sigaction *oact)
{
	return (user_syscall(SYS_sigaction, sig, (long)act, (long)oact, 0));
}

static long
sys_lseek(long fd, long off, int whence)
{
	return (user_syscall(SYS_lseek, fd, off, whence, 0));
}

static long
sys_fstat(long fd, void *buf)
{
	return (user_syscall(SYS_fstat, fd, (long)buf, 0, 0));
}

#define SYS_vfork		66

static long
sys_fork(void)
{
	return (user_syscall(SYS_fork, 0, 0, 0, 0));
}

static long
sys_vfork(void)
{
	return (user_syscall(SYS_vfork, 0, 0, 0, 0));
}

static long
sys_wait4(long pid, int *status, int options)
{
	return (user_syscall(SYS_wait4, pid, (long)status, options, 0));
}

static long
sys_execve(const char *path, char *const *argv, char *const *envp)
{
	return (user_syscall(SYS_execve, (long)path, (long)argv, (long)envp, 0));
}

static long
sys_getpid(void)
{
	return (user_syscall(SYS_getpid, 0, 0, 0, 0));
}

static long
sys_getppid(void)
{
	return (user_syscall(SYS_getppid, 0, 0, 0, 0));
}

static long
sys_getuid(void)
{
	return (user_syscall(SYS_getuid, 0, 0, 0, 0));
}

static long
sys_exit(int code)
{
	return (user_syscall(SYS_exit, code, 0, 0, 0));
}

static usize
slen(const char *s)
{
	usize n = 0;

	while (s[n] != '\0')
		n++;
	return (n);
}

static void
puts(const char *s)
{
	sys_write(1, s, slen(s));
}

static void
putbuf(const char *buf, long n)
{
	if (n > 0)
		sys_write(1, buf, (usize)n);
}

static void
signal_handler(int sig)
{
	(void)sig;
	puts("userland: signal handler invoked\n");
}

static int
user_main(void)
{
	char rbuf[128];
	char dbuf[256];
	long fd, n, i;

	puts("userland: hello from FreeBSD-ABI Thumb userland\n");

	fd = sys_open("/hello.txt", O_RDONLY, 0);
	if (fd < 0) {
		puts("userland: open /hello.txt failed\n");
		return (1);
	}
	n = sys_read(fd, rbuf, sizeof(rbuf));
	puts("userland: /hello.txt says: ");
	putbuf(rbuf, n);
	if (n <= 0 || rbuf[n - 1] != '\n')
		puts("\n");
	{
		char sbuf[5];
		if (sys_lseek(fd, 6, 0) != 6 ||
		    sys_read(fd, sbuf, sizeof(sbuf)) != 5 ||
		    sbuf[0] != 'f' || sbuf[4] != ' ' ||
		    sys_fstat(fd, dbuf) != 0 ||
		    sys_fstatat(-2, "/hello.txt", dbuf) != 0) {
			puts("userland: lseek/fstat failed\n");
			return (25);
		}
		puts("userland: lseek/fstat/fstatat vnode ok\n");
	}
	sys_close(fd);

	fd = sys_open("/created.txt", O_CREAT | O_WRONLY | O_TRUNC, 0644);
	if (fd < 0) {
		puts("userland: create /created.txt failed\n");
		return (2);
	}
	puts("userland: writing /created.txt via write(2)\n");
	n = sys_write(fd, "written by userland syscall\n", 29);
	sys_close(fd);
	if (n != 29) {
		puts("userland: write short\n");
		return (3);
	}

	fd = sys_open("/created.txt", O_RDONLY, 0);
	n = sys_read(fd, rbuf, sizeof(rbuf));
	sys_close(fd);
	puts("userland: read back /created.txt: ");
	putbuf(rbuf, n);

	{
		long mr = sys_mkdir("/etc");
		if (mr != 0 && mr != -17) {	/* EEXIST from M7c key seed */
			puts("userland: mkdir /etc failed\n");
			return (10);
		}
	}
	{
		char big[768];
		long i, wn;
		for (i = 0; i < (long)sizeof(big); i++)
			big[i] = (char)('A' + (i % 26));
		fd = sys_open("/etc/motd", O_CREAT | O_WRONLY | O_TRUNC, 0644);
		if (fd < 0) {
			puts("userland: create /etc/motd failed\n");
			return (11);
		}
		wn = sys_write(fd, big, sizeof(big));
		sys_close(fd);
		if (wn != (long)sizeof(big)) {
			puts("userland: large write failed\n");
			return (12);
		}
		fd = sys_open("/etc/motd", O_RDONLY, 0);
		wn = sys_read(fd, big, sizeof(big));
		sys_close(fd);
		if (wn != (long)sizeof(big) || big[0] != 'A' ||
		    big[767] != (char)('A' + (767 % 26))) {
			puts("userland: large readback mismatch\n");
			return (13);
		}
		puts("userland: /etc/motd 768-byte ramfs file ok\n");
		fd = sys_open("/etc/temp", O_CREAT | O_WRONLY, 0644);
		if (fd < 0 || sys_close(fd) != 0 ||
		    sys_unlink("/etc/temp") != 0) {
			puts("userland: unlink /etc/temp failed\n");
			return (14);
		}
	}

	fd = sys_open("/", O_RDONLY | O_DIRECTORY, 0);
	if (fd < 0) {
		puts("userland: open / failed\n");
		return (4);
	}
	n = sys_getdirentries(fd, dbuf, sizeof(dbuf), 0);
	sys_close(fd);
	printf_entries:
	puts("userland: getdirentries(/) = ");
	{
		char num[16];
		int p = 0, v = (int)n;
		if (v < 0) {
			num[p++] = '-';
			v = -v;
		}
		if (v == 0)
			num[p++] = '0';
		while (v > 0) {
			char tmp[12];
			int t = 0;
			while (v > 0) {
				tmp[t++] = (char)('0' + (v % 10));
				v /= 10;
			}
			while (t > 0)
				num[p++] = tmp[--t];
		}
		num[p] = '\0';
		puts(num);
		puts(" bytes, entries:");
	}
	for (i = 0; i < n; ) {
		struct dirent *dp = (struct dirent *)(dbuf + i);
		if (dp->d_reclen == 0)
			break;
		puts(" ");
		putbuf(dp->d_name, (long)dp->d_namlen);
		i += dp->d_reclen;
	}
	puts("\n");
	if (n < 0)
		return (5);
	{
		char zbuf[16];
		long i2, rr;
		fd = sys_open("/dev/zero", O_RDONLY, 0);
		if (fd < 0) {
			puts("userland: open /dev/zero failed\n");
			return (17);
		}
		rr = sys_read(fd, zbuf, sizeof(zbuf));
		sys_close(fd);
		for (i2 = 0; i2 < (long)sizeof(zbuf); i2++)
			if (zbuf[i2] != 0)
				break;
		if (rr != (long)sizeof(zbuf) || i2 != (long)sizeof(zbuf)) {
			puts("userland: /dev/zero read failed\n");
			return (18);
		}
		fd = sys_open("/dev/null", O_WRONLY, 0);
		if (fd < 0) {
			puts("userland: open /dev/null failed\n");
			return (19);
		}
		if (sys_write(fd, "discard", 7) != 7) {
			puts("userland: /dev/null write failed\n");
			return (20);
		}
		sys_close(fd);
		fd = sys_open("/dev/console", O_WRONLY, 0);
		if (fd < 0) {
			puts("userland: open /dev/console failed\n");
			return (21);
		}
		if (sys_write(fd, "userland: /dev/console write ok\n", 32) != 32) {
			puts("userland: /dev/console write failed\n");
			return (22);
		}
		sys_close(fd);
		puts("userland: /dev/zero, /dev/null and /dev/console vnodes ok\n");
	}
#ifndef RP_M5_SMALL
	if (sys_open((const char *)0x20000000, O_RDONLY, 0) != -14) {
		puts("userland: copyin EFAULT check failed\n");
		return (26);
	}
#endif
#ifndef RP_M5_SMALL
	{
		struct u_sigaction act;
		act.handler = signal_handler;
		act.flags = 0;
		act.mask[0] = act.mask[1] = act.mask[2] = act.mask[3] = 0;
		if (sys_sigaction(30, &act, 0) != 0 ||
		    sys_sigaction(31, &act, 0) != 0 ||
		    sys_kill(sys_getpid(), 30) != 0) {
			puts("userland: sigaction/kill failed\n");
			return (27);
		}
		puts("userland: sigaction/sigreturn ok\n");
	}
#ifdef RP_TEST_VFORK
	{
		long pid = sys_vfork();
		int st = 0;
		long wr;
		if (pid < 0) {
			puts("userland: vfork failed\n");
			return (28);
		}
		if (pid == 0) {
			sys_exit(9);
			for (;;)
				;
		}
		if (pid == 0 || sys_wait4(pid, &st, 0) != pid ||
		    st != (9 << 8)) {
			puts("userland: vfork/wait status mismatch\n");
			return (29);
		}
		puts("userland: vfork parent-blocked/exec status ok\n");
	}
#endif
	{
		long pid = sys_fork();
		int st = 0;
		long wr;
		if (pid < 0) {
			puts("userland: fork failed\n");
			return (23);
		}
		if (pid == 0) {
			puts("userland: fork child running\n");
			if (sys_kill(sys_getpid(), 0) != 0 ||
			    sys_kill(999, 0) != -3 ||
			    sys_kill(sys_getppid(), 31) != 0) {
				puts("userland: kill probe failed\n");
				sys_exit(8);
			}
			sys_exit(7);
			for (;;)
				;
		}
		wr = sys_wait4(pid, &st, 0);
		if (wr == -4) {
			puts("userland: wait4 interrupted, retrying\n");
			wr = sys_wait4(pid, &st, 0);
		}
		if (wr != pid || st != (7 << 8)) {
			puts("userland: wait4 status mismatch\n");
			return (24);
		}
		puts("userland: fork/wait4 child exit status ok\n");
	}
#endif
#ifndef RP_M5_SMALL
	{
		volatile long spin = 0;
		for (long si = 0; si < 3000000; si++)
			spin += si;
		if (spin == -1)
			puts("unreachable\n");
	}
#endif
	puts("userland: all syscalls ok, calling execve(/bin/hello)\n");
	if (sys_getpid() <= 0 || sys_getuid() != 0) {
		puts("userland: getpid/getuid failed\n");
		return (15);
	}
	{
		char *av[] = { "hello", "arg1", 0 };
		char *ev[] = { "K=V", 0 };
		if (sys_execve("/bin/hello", av, ev) != 0) {
			puts("userland: execve /bin/hello failed\n");
			return (16);
		}
	}
	/* On success the kernel redirects the SVC return frame to /bin/hello. */
	for (;;)
		;
	return (0);
}

__attribute__((section(".text.start"), used))
void
_start(void)
{
	user_main();
}
