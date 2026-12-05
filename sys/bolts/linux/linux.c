// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * linux.c - a bolt that declares the "linux" compatibility mode.
 *
 * Programs built for the Linux x86_64 system call ABI run under this mode
 * (compat=linux in the boot manifest).  The ABI is the one the Linux tree
 * publishes in arch/x86/entry/syscalls/syscall_64.tbl: the call number goes
 * in %rax, arguments in %rdi %rsi %rdx %r10 %r8 %r9, the result comes back
 * in %rax, and an error is -errno.  The code here is written for this
 * kernel and implements the calls a static C program needs.
 *
 * The image is loaded by the ordinary static ELF loader.  The mode then
 * builds the start-up stack that a Linux program's _start expects: argc,
 * argv, an empty environment and the auxiliary vector.
 *
 * Memory: brk grows one heap from BRK_BASE; mmap hands out anonymous pages
 * from MMAP_BASE upward.  Protections are recorded by nothing: mprotect
 * succeeds and every mapped page is readable, writable and executable,
 * the same as native processes.
 *
 * Calls not implemented return -ENOSYS, as Linux does for unknown numbers.
 */
#include <ulx/abi.h>
#include <ulx/module.h>
#include <ulx/elf.h>

#define NR_read           0
#define NR_rt_sigaction   13
#define NR_rt_sigprocmask 14
#define NR_write          1
#define NR_mmap           9
#define NR_mprotect      10
#define NR_munmap        11
#define NR_brk           12
#define NR_ioctl         16
#define NR_writev        20
#define NR_getpid        39
#define NR_exit          60
#define NR_uname         63
#define NR_arch_prctl   158
#define NR_set_tid_addr 218
#define NR_exit_group   231

#define LX_EBADF    9
#define LX_ENOMEM  12
#define LX_EFAULT  14
#define LX_ENODEV  19
#define LX_EINVAL  22
#define LX_ENOTTY  25

#define LX_PAGE        4096ULL
#define MAP_FIXED      0x10
#define MAP_ANONYMOUS  0x20
#define ARCH_SET_FS    0x1002
#define ARCH_GET_FS    0x1003

/* Address-space layout chosen by this mode (not the Linux layout). */
#define BRK_BASE    0x0000010000000000ULL   /* heap starts here          */
#define MMAP_BASE   0x0000200000000000ULL   /* anonymous maps start here */
#define MMAP_LIMIT  0x00007e0000000000ULL   /* and must stay below this  */
#define MMAP_MAX    (1ULL << 32)            /* largest single mapping    */

/* indices into the process's mode state (ulx_proc_state()) */
#define ST_BRK    0
#define ST_MMAP   1
#define ST_INIT   2

/* struct utsname: six fields of 65 bytes each */
#define UTS_FIELD 65
#define UTS_LEN   (6 * UTS_FIELD)

/* struct iovec: base and length, both 64-bit */
struct lx_iovec {
	uint64_t base;
	uint64_t len;
};

static void state_init(uint64_t *st)
{
	if (!st[ST_INIT]) {
		st[ST_BRK] = BRK_BASE;
		st[ST_MMAP] = MMAP_BASE;
		st[ST_INIT] = 1;
	}
}

/* ---- files: only the standard streams exist ---- */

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

static long lx_writev(long fd, long uiov, long iovcnt)
{
	long total = 0;

	if (iovcnt < 0 || iovcnt > 1024)
		return -LX_EINVAL;
	for (long i = 0; i < iovcnt; i++) {
		struct lx_iovec v;
		long r;

		if (ulx_user_copy_in(&v, (uint64_t)uiov + (uint64_t)i * sizeof(v), sizeof(v)) < 0)
			return total ? total : -LX_EFAULT;
		if (v.len > (uint64_t)0x7fffffff)
			return -LX_EINVAL;
		r = lx_write(fd, (long)v.base, (long)v.len);
		if (r < 0)
			return total ? total : r;
		total += r;
		if ((uint64_t)r < v.len)
			break;
	}
	return total;
}

/* There are no terminals, so every terminal control request is refused. */
static long lx_ioctl(long fd, long req, long arg)
{
	(void)fd; (void)req; (void)arg;
	return -LX_ENOTTY;
}

/* ---- memory ---- */

static long lx_brk(long req)
{
	uint64_t *st = ulx_proc_state();
	uint64_t cur;

	state_init(st);
	cur = st[ST_BRK];
	if (req == 0 || (uint64_t)req < BRK_BASE || (uint64_t)req >= MMAP_BASE)
		return (long)cur;
	if ((uint64_t)req > cur &&
	    ulx_user_map_zero(cur, (uint64_t)req - cur) < 0)
		return (long)cur;      /* could not grow: the old break stays */
	st[ST_BRK] = (uint64_t)req;
	return req;
}

static long lx_mmap(long addr, long len, long prot, long flags, long fd, long off)
{
	uint64_t *st = ulx_proc_state();
	uint64_t va, size;

	(void)prot; (void)fd; (void)off;
	state_init(st);
	if (!(flags & MAP_ANONYMOUS))
		return -LX_ENODEV;     /* no files to map */
	if (len <= 0 || (uint64_t)len > MMAP_MAX)
		return -LX_EINVAL;
	size = ALIGN_UP((uint64_t)len, LX_PAGE);

	if (flags & MAP_FIXED) {
		if (addr < 0 || ((uint64_t)addr & (LX_PAGE - 1)))
			return -LX_EINVAL;
		va = (uint64_t)addr;
		if (ulx_user_unmap(va, size) < 0)  /* replace what is there */
			return -LX_EINVAL;
	} else {
		va = st[ST_MMAP];
		if (va + size > MMAP_LIMIT)
			return -LX_ENOMEM;
		st[ST_MMAP] = va + size;
	}
	if (ulx_user_map_zero(va, size) < 0)
		return -LX_ENOMEM;
	return (long)va;
}

static long lx_munmap(long addr, long len)
{
	if (addr < 0 || ((uint64_t)addr & (LX_PAGE - 1)) || len <= 0)
		return -LX_EINVAL;
	if (ulx_user_unmap((uint64_t)addr, ALIGN_UP((uint64_t)len, LX_PAGE)) < 0)
		return -LX_EINVAL;
	return 0;
}

/* Protections are not enforced in this kernel (see the header comment). */
static long lx_mprotect(long addr, long len, long prot)
{
	(void)addr; (void)len; (void)prot;
	return 0;
}

/* ---- signals ----
 * No signal is ever delivered in this kernel, so a handler is accepted and
 * never run.  The calls succeed, so programs whose start-up code installs
 * handlers (libc does) can go on. */

static long lx_rt_sigaction(long sig, long act, long oact, long sigsetsize)
{
	static const uint8_t zero[32];        /* struct sigaction, all clear */

	(void)act;
	if (sigsetsize != 8)
		return -LX_EINVAL;
	if (sig < 1 || sig > 64 || sig == 9 || sig == 19)   /* SIGKILL, SIGSTOP */
		return -LX_EINVAL;
	if (oact && ulx_user_copy_out((uint64_t)oact, zero, sizeof(zero)) < 0)
		return -LX_EFAULT;
	return 0;
}

static long lx_rt_sigprocmask(long how, long set, long oset, long sigsetsize)
{
	uint64_t none = 0;

	(void)how; (void)set;
	if (sigsetsize != 8)
		return -LX_EINVAL;
	if (oset && ulx_user_copy_out((uint64_t)oset, &none, sizeof(none)) < 0)
		return -LX_EFAULT;
	return 0;
}

/* ---- process and thread state ---- */

static long lx_arch_prctl(long code, long addr)
{
	uint64_t fs;

	switch (code) {
	case ARCH_SET_FS:
		if (addr < 0 || ulx_proc_set_fs_base((uint64_t)addr) < 0)
			return -LX_EINVAL;
		return 0;
	case ARCH_GET_FS:
		fs = ulx_proc_fs_base();
		if (ulx_user_copy_out((uint64_t)addr, &fs, sizeof(fs)) < 0)
			return -LX_EFAULT;
		return 0;
	default:
		return -LX_EINVAL;
	}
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
	switch (nr) {
	case NR_read:       return lx_read(a0, a1, a2);
	case NR_write:      return lx_write(a0, a1, a2);
	case NR_writev:     return lx_writev(a0, a1, a2);
	case NR_ioctl:      return lx_ioctl(a0, a1, a2);
	case NR_mmap:       return lx_mmap(a0, a1, a2, a3, a4, a5);
	case NR_mprotect:   return lx_mprotect(a0, a1, a2);
	case NR_munmap:     return lx_munmap(a0, a1);
	case NR_brk:        return lx_brk(a0);
	case NR_arch_prctl: return lx_arch_prctl(a0, a1);
	case NR_rt_sigaction:   return lx_rt_sigaction(a0, a1, a2, a3);
	case NR_rt_sigprocmask: return lx_rt_sigprocmask(a0, a1, a2, a3);
	case NR_set_tid_addr:
	case NR_getpid:     return ulx_current_pid();
	case NR_uname:      return lx_uname(a0);
	case NR_exit:
	case NR_exit_group:
		ulx_proc_exit((int)a0);
	default:
		return ULX_ENOSYS;
	}
}

/* ---- loading ---- */

#define AT_NULL      0
#define AT_PHDR      3
#define AT_PHENT     4
#define AT_PHNUM     5
#define AT_PAGESZ    6
#define AT_ENTRY     9
#define AT_UID      11
#define AT_EUID     12
#define AT_GID      13
#define AT_EGID     14
#define AT_HWCAP    16
#define AT_CLKTCK   17
#define AT_SECURE   23
#define AT_RANDOM   25

/* Where the start-up data sits on the top stack page. */
#define STK_STRING  3900       /* argv[0] */
#define STK_RANDOM  4080       /* AT_RANDOM bytes: 16 */

static int linux_load(uint64_t cr3, const void *image, size_t len,
		      uint64_t *entry, uint64_t *sp)
{
	const struct elf64_ehdr *eh = image;
	const struct elf64_phdr *ph;
	const uint8_t *img = image;
	uint64_t phdr_va = 0, base = USER_STACK_TOP - LX_PAGE;
	uint64_t page[LX_PAGE / 8];
	uint8_t *b = (uint8_t *)page;
	static const char prog[] = "program";
	unsigned n = 0;

	if (len < sizeof(*eh) || eh->e_phentsize != sizeof(*ph) || eh->e_phnum == 0)
		return -1;
	if (eh->e_phoff > len || eh->e_phnum * sizeof(*ph) > len - eh->e_phoff)
		return -1;
	ph = (const void *)(img + eh->e_phoff);

	/* AT_PHDR is the address of the program headers.  As Linux does, it
	 * is computed from the first loadable segment.  A standard static link
	 * maps the headers there, so libc can read them; an image that does not
	 * map them gets an address the program will not use. */
	for (unsigned i = 0; i < eh->e_phnum; i++) {
		if (ph[i].p_type != PT_LOAD)
			continue;
		phdr_va = ph[i].p_vaddr - ph[i].p_offset + eh->e_phoff;
		break;
	}
	if (!phdr_va)
		return -1;

	if (ulx_proc_load_elf(cr3, image, len, entry) < 0)
		return -1;

	/* words: argc, argv, NULL, envp NULL, then the auxiliary vector */
	memset(page, 0, sizeof(page));
	page[n++] = 1;                               /* argc */
	page[n++] = base + STK_STRING;               /* argv[0] */
	page[n++] = 0;                               /* end of argv */
	page[n++] = 0;                               /* end of envp (empty) */
#define AUX(t, v) do { page[n++] = (t); page[n++] = (uint64_t)(v); } while (0)
	AUX(AT_PHDR,    phdr_va);
	AUX(AT_PHENT,   sizeof(*ph));
	AUX(AT_PHNUM,   eh->e_phnum);
	AUX(AT_PAGESZ,  LX_PAGE);
	AUX(AT_ENTRY,   *entry);
	AUX(AT_UID,     0);
	AUX(AT_EUID,    0);
	AUX(AT_GID,     0);
	AUX(AT_EGID,    0);
	AUX(AT_HWCAP,   0);
	AUX(AT_CLKTCK,  100);
	AUX(AT_SECURE,  0);
	AUX(AT_RANDOM,  base + STK_RANDOM);
	AUX(AT_NULL,    0);
#undef AUX

	memcpy(b + STK_STRING, prog, sizeof(prog));
	for (unsigned i = 0; i < 16; i++)            /* fixed, not random */
		b[STK_RANDOM + i] = (uint8_t)(0xa5 ^ (i * 17));

	if (ulx_write_user(cr3, base, page, LX_PAGE) < 0)
		return -1;
	*sp = base;                                  /* argc: 16-byte aligned */
	return 0;
}

static const struct ulx_compat linux_mode = {
	.name    = "linux",
	.load    = linux_load,
	.syscall = linux_syscall,
};

static int linux_init(void)
{
	return ulx_compat_register(&linux_mode) == 0 ? 0 : -1;
}

ULX_MODULE(ULX_BOLT, "linux-compat", linux_init, NULL);
