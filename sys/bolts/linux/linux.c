// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * linux.c - a bolt that declares the "linux" compatibility mode.
 *
 * Programs built for the Linux x86_64 system call ABI run under this mode
 * (compat=linux in the boot manifest).  The ABI is the one the Linux tree
 * publishes in arch/x86/entry/syscalls/syscall_64.tbl: the call number goes
 * in %rax, arguments in %rdi %rsi %rdx %r10 %r8 %r9, the result comes back
 * in %rax, and an error is -errno.  The code here is written for this
 * kernel; it implements the calls a small static program needs.
 *
 * Calls not implemented return -ENOSYS, as Linux does for unknown numbers.
 * The image is loaded by the ordinary ELF loader, so the program must be a
 * static ET_EXEC: there is no dynamic linker.
 */
#include <ulx/abi.h>
#include <ulx/module.h>

#define NR_read        0
#define NR_write       1
#define NR_getpid     39
#define NR_exit       60
#define NR_uname      63
#define NR_exit_group 231

#define LX_EBADF   9
#define LX_EFAULT 14
#define LX_EINVAL 22

/* struct utsname: six fields of 65 bytes each */
#define UTS_FIELD 65
#define UTS_LEN   (6 * UTS_FIELD)

static long lx_read(long fd, long uaddr, long count)
{
	(void)uaddr; (void)count;
	if (fd == 0)
		return 0;              /* standard input is empty: end of file */
	return -LX_EBADF;
}

static long lx_write(long fd, long uaddr, long count)
{
	char chunk[128];
	long done = 0;

	if (fd != 1 && fd != 2)
		return -LX_EBADF;
	if (count < 0)
		return -LX_EINVAL;
	while (done < count) {
		size_t n = (size_t)(count - done) < sizeof(chunk)
			   ? (size_t)(count - done) : sizeof(chunk);

		if (ulx_user_copy_in(chunk, (uint64_t)uaddr + (uint64_t)done, n) < 0)
			return done ? done : -LX_EFAULT;
		ulx_console_write(chunk, n);
		done += (long)n;
	}
	return done;
}

static long lx_uname(long uaddr)
{
	static const char *const fields[6] = {
		"Linux", "unlax", "6.0.0-unlax", "#1", "x86_64", "(none)",
	};
	char uts[UTS_LEN];

	memset(uts, 0, sizeof(uts));
	for (unsigned i = 0; i < 6; i++) {
		size_t n = strlen(fields[i]);

		if (n >= UTS_FIELD)
			n = UTS_FIELD - 1;
		memcpy(uts + i * UTS_FIELD, fields[i], n);
	}
	if (ulx_user_copy_out((uint64_t)uaddr, uts, sizeof(uts)) < 0)
		return -LX_EFAULT;
	return 0;
}

static long linux_syscall(long nr, long a0, long a1, long a2,
			  long a3, long a4, long a5)
{
	(void)a3; (void)a4; (void)a5;
	switch (nr) {
	case NR_read:
		return lx_read(a0, a1, a2);
	case NR_write:
		return lx_write(a0, a1, a2);
	case NR_getpid:
		return ulx_current_pid();
	case NR_uname:
		return lx_uname(a0);
	case NR_exit:
	case NR_exit_group:
		ulx_proc_exit((int)a0);
	default:
		return ULX_ENOSYS;
	}
}

static const struct ulx_compat linux_mode = {
	.name    = "linux",
	.load    = NULL,               /* the ordinary static ELF loader */
	.syscall = linux_syscall,
};

static int linux_init(void)
{
	return ulx_compat_register(&linux_mode) == 0 ? 0 : -1;
}

ULX_MODULE(ULX_BOLT, "linux-compat", linux_init, NULL);
