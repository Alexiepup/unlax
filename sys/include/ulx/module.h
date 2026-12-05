/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * module.h - kernel extensions: bolts and drivers.
 *
 * Both kinds are relocatable ELF objects (ET_REL) that the kernel loads
 * at boot from the initrd.  Each one carries exactly one descriptor in
 * the `.ulx_module` section, written with ULX_MODULE().
 *
 *   ULX_BOLT    extends the kernel itself.  A bolt may add new syscalls
 *               (numbers SYS_BOLT_BASE..SYS_BOLT_LIMIT-1) and may use the
 *               bolt-only API.  Think: a new syscall family.
 *
 *   ULX_DRIVER  an ordinary kernel driver.  It may attach IRQ handlers and
 *               use the general kernel API, but it cannot change the
 *               syscall table.
 *
 * Modules are not linked against a fixed kernel build.  They reference
 * kernel symbols by name; the loader resolves them against the table in
 * kern/ksyms.c and refuses to load a module with an unknown symbol.
 */
#ifndef ULX_MODULE_H
#define ULX_MODULE_H

#include <ulx/kernel.h>

#define ULX_MODULE_MAGIC  0x554c4d44u   /* "ULMD" */
#define ULX_MODULE_NAME_MAX 32

enum ulx_module_kind {
	ULX_BOLT   = 1,
	ULX_DRIVER = 2,
};

struct ulx_module {
	uint32_t magic;
	uint32_t kind;
	char     name[ULX_MODULE_NAME_MAX];
	int    (*init)(void);
	void   (*exit)(void);
};

#define ULX_MODULE(KIND, NAME, INIT, EXIT)                                  \
	__used __section(".ulx_module")                                     \
	static const struct ulx_module ulx_module_desc = {                  \
		.magic = ULX_MODULE_MAGIC,                                  \
		.kind  = (KIND),                                            \
		.name  = NAME,                                              \
		.init  = (INIT),                                            \
		.exit  = (EXIT),                                            \
	}

/* ---- API available to every module (exported by kern/ksyms.c) ---- */

typedef long (*ulx_syscall_fn)(long a0, long a1, long a2,
			       long a3, long a4, long a5);

/* bolt-only: install a syscall handler; returns the number or -1 */
int ulx_syscall_register(int nr, ulx_syscall_fn fn, const char *name);

/* IRQ lines (drivers): attach a handler, then unmask the line */
typedef void (*ulx_irq_handler_fn)(void *arg);
int ulx_irq_attach(unsigned irq, ulx_irq_handler_fn fn, void *arg);
void ulx_irq_enable(unsigned irq);

/* physical memory, returned as direct-mapped pointers */
void *ulx_alloc_pages(size_t npages);
void ulx_free_pages(void *p, size_t npages);

/* ---- compatibility modes (bolt-only) ----
 *
 * A mode changes how a process's program image is built and how its system
 * calls are handled.  It is selected by the boot manifest, never by the
 * process itself:  name@compat=MODE  (see abi.h).  A process in a mode gets
 * the mode's syscall handler for every system call, and the core table is
 * not consulted for it.  A bolt cannot be unloaded while a process is in one
 * of its modes.
 */
struct ulx_compat {
	const char *name;
	/* Build the address space from the image.  Return 0 and set *entry, or
	 * a negative error.  NULL means the ordinary ELF loader. */
	/* The stack pages are already mapped.  Set *entry, and *sp to the
	 * initial user stack pointer (default USER_STACK_TOP - 8).  Return 0,
	 * or a negative error. */
	int (*load)(uint64_t cr3, const void *image, size_t len,
		    uint64_t *entry, uint64_t *sp);
	/* Every system call of a process in this mode comes here.  Returns the
	 * result, or a negative error. */
	long (*syscall)(long nr, long a0, long a1, long a2,
			long a3, long a4, long a5);
};

int ulx_compat_register(const struct ulx_compat *mode);

/* Helpers for modes.  They act on the calling process (cur_proc). */
int  ulx_user_copy_in(void *dst, uint64_t uaddr, size_t len);
int  ulx_user_copy_out(uint64_t uaddr, const void *src, size_t len);
int  ulx_proc_load_elf(uint64_t cr3, const void *image, size_t len, uint64_t *entry);
int  ulx_map_user_data(uint64_t cr3, uint64_t va, const void *src, size_t len);
void ulx_console_write(const void *buf, size_t len);
int  ulx_current_pid(void);

/* Memory and thread state.  Map/unmap act on the calling process. */
int      ulx_write_user(uint64_t cr3, uint64_t va, const void *src, size_t len);
int      ulx_user_map_zero(uint64_t va, size_t len);
int      ulx_user_unmap(uint64_t va, size_t len);
int      ulx_proc_set_fs_base(uint64_t base);
uint64_t ulx_proc_fs_base(void);
uint64_t *ulx_proc_state(void);
__noreturn void ulx_proc_exit(int status);

#endif /* ULX_MODULE_H */
