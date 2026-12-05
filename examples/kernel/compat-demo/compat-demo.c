// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * compat-demo.c - a bolt that declares the "demo" compatibility mode.
 *
 * A process started with compat=demo in its boot manifest runs under this
 * mode.  Its system calls go to demo_syscall() and never reach the core
 * table, so here getpid is refused and the numbers 0x10..0x12 mean write,
 * getpid and exit.  Its image is loaded by demo_load(), which also maps a
 * data page at DEMO_PAGE before the program starts.
 */
#include <ulx/abi.h>
#include <ulx/module.h>

#define DEMO_WRITE   0x10
#define DEMO_GETPID  0x11
#define DEMO_EXIT    0x12
#define DEMO_PAGE    0x500000ULL

static const char page_text[] = "data page ok\n";
static const char prefix[] = "[demo] ";

static int demo_load(uint64_t cr3, const void *image, size_t len,
		     const struct ulx_exec_args *args,
		     uint64_t *entry, uint64_t *sp)
{
	(void)args;               /* the demo takes no arguments */
	(void)sp;                 /* the default stack pointer is fine */
	if (ulx_proc_load_elf(cr3, image, len, entry) < 0)
		return -1;
	return ulx_map_user_data(cr3, DEMO_PAGE, page_text, sizeof(page_text));
}

static long demo_syscall(long nr, long a0, long a1, long a2,
			 long a3, long a4, long a5)
{
	char buf[64];

	(void)a2; (void)a3; (void)a4; (void)a5;
	switch (nr) {
	case DEMO_WRITE:
		if (a1 < 0 || a1 > (long)sizeof(buf))
			return ULX_EINVAL;
		if (ulx_user_copy_in(buf, (uint64_t)a0, (size_t)a1) < 0)
			return ULX_EINVAL;
		ulx_console_write(prefix, sizeof(prefix) - 1);
		ulx_console_write(buf, (size_t)a1);
		return a1;
	case DEMO_GETPID:
		return 4242;          /* this mode numbers its processes itself */
	case DEMO_EXIT:
		ulx_proc_exit((int)a0);
	default:
		return ULX_ENOSYS;
	}
}

static const struct ulx_compat demo_mode = {
	.name    = "demo",
	.load    = demo_load,
	.syscall = demo_syscall,
};

static int demo_init(void)
{
	return ulx_compat_register(&demo_mode) == 0 ? 0 : -1;
}

ULX_MODULE(ULX_BOLT, "compat-demo", demo_init, NULL);
