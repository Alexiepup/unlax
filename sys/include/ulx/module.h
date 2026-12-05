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

/* ---- PCI devices ----
 *
 * Devices are found by class code.  The kernel enumerates the bus once at
 * boot; a driver asks for the index-th device of a class (ULX_PCI_ANY
 * matches any programming interface) and gets a copy of its description.
 */
#define ULX_PCI_ANY      0xffu
#define ULX_PCI_MAX_BARS 6

struct ulx_pci_dev {
	uint8_t  bus, dev, func;
	uint16_t vendor, device;
	uint8_t  class_code, subclass, prog_if, irq_line;
	uint64_t bar[ULX_PCI_MAX_BARS];       /* base address, 0 if absent      */
	uint64_t bar_size[ULX_PCI_MAX_BARS];  /* decoded size in bytes          */
	uint8_t  bar_io[ULX_PCI_MAX_BARS];    /* 1 = I/O space, 0 = memory      */
};

/* Copy the index-th device of this class into *out.  0 on success, ULX_ENOENT if none. */
int ulx_pci_find(uint8_t class_code, uint8_t subclass, uint8_t prog_if,
		 unsigned index, struct ulx_pci_dev *out);

/* Turn on memory decoding and bus mastering (DMA), and turn off INTx. */
int ulx_pci_enable(const struct ulx_pci_dev *d);

/* Map memory BAR `bar` uncached into the kernel.  NULL if it is absent or I/O. */
void *ulx_pci_map_bar(const struct ulx_pci_dev *d, unsigned bar);

/* ---- block devices ----
 *
 * A driver registers one struct ulx_block_dev per disk.  The kernel checks
 * every request (device registered, range inside the device, buffer
 * present) before it calls the driver.  Buffers are ordinary kernel memory;
 * a driver that needs DMA-capable memory copies through its own buffers.
 * A device belongs to the module that registered it, and that module cannot
 * be unloaded while the device exists.
 */
#define ULX_BLOCK_NAME_MAX 16

struct ulx_block_dev;

struct ulx_block_ops {
	int (*read)(struct ulx_block_dev *dev, uint64_t lba, uint32_t count, void *buf);
	int (*write)(struct ulx_block_dev *dev, uint64_t lba, uint32_t count, const void *buf);
	int (*flush)(struct ulx_block_dev *dev);   /* may be NULL: nothing to flush */
};

struct ulx_block_dev {
	char      name[ULX_BLOCK_NAME_MAX];
	uint32_t  sector_size;                /* 512, 1024, 2048 or 4096 bytes */
	uint64_t  sectors;
	const struct ulx_block_ops *ops;
	void     *priv;                       /* the driver's own state          */
};

int ulx_block_register(struct ulx_block_dev *dev);
int ulx_block_unregister(struct ulx_block_dev *dev);
struct ulx_block_dev *ulx_block_lookup(const char *name);
int ulx_block_read(struct ulx_block_dev *dev, uint64_t lba, uint32_t count, void *buf);
int ulx_block_write(struct ulx_block_dev *dev, uint64_t lba, uint32_t count, const void *buf);
int ulx_block_flush(struct ulx_block_dev *dev);

/* ---- LaxFS volumes (read-only) ----
 *
 * A volume is a LaxFS filesystem that starts at byte 0 of a registered block
 * device, named as the device is (for example "nvme2").  Paths are absolute
 * and are resolved from the volume's root; ".." is refused.  Volumes are
 * never unmounted.  Sizes are in bytes and modes are st_mode values. */
struct ulx_volume;
int ulx_volume_mount(const char *block_name, struct ulx_volume **out);
int ulx_volume_resolve(struct ulx_volume *v, const char *path, uint64_t *ino);
int ulx_volume_stat(struct ulx_volume *v, uint64_t ino, uint64_t *size, uint32_t *mode);
int ulx_volume_read(struct ulx_volume *v, uint64_t ino, uint64_t off,
		    void *buf, size_t len, size_t *got);

/* List a directory one entry at a time.  Start with *cookie = 0 and call
 * again for each entry; the name is copied to name (at least 256 bytes) and
 * terminated.  Entries come in hash order, and "." and ".." are not listed.
 * Returns ULX_ENOENT after the last entry. */
int ulx_volume_readdir(struct ulx_volume *v, uint64_t dir, uint64_t *cookie,
		       char *name, size_t *namelen, uint64_t *ino, uint8_t *type);

/* ---- compatibility modes (bolt-only) ----
 *
 * A mode changes how a process's program image is built and how its system
 * calls are handled.  It is selected by the boot manifest, never by the
 * process itself:  name@compat=MODE  (see abi.h).  A process in a mode gets
 * the mode's syscall handler for every system call, and the core table is
 * not consulted for it.  A bolt cannot be unloaded while a process is in one
 * of its modes.
 */
/* The arguments and environment of a program that exec starts.  strs holds
 * argc + envc NUL-terminated strings, one after another and filling len
 * bytes: the arguments first, then the environment. */
struct ulx_exec_args {
	uint32_t    argc;
	uint32_t    envc;
	const char *strs;
	size_t      len;
};

struct ulx_compat {
	const char *name;
	/* The stack pages are already mapped.  Build the address space from the
	 * image and the arguments (NULL: one argument, "program", and no
	 * environment).  Set *entry, and *sp to the initial user stack pointer
	 * (default USER_STACK_TOP - 8).  Return 0, or a negative error.  NULL
	 * load means the ordinary ELF loader, which ignores the arguments. */
	int (*load)(uint64_t cr3, const void *image, size_t len,
		    const struct ulx_exec_args *args,
		    uint64_t *entry, uint64_t *sp);
	/* Every system call of a process in this mode comes here.  Returns the
	 * result, or a negative error. */
	long (*syscall)(long nr, long a0, long a1, long a2,
			long a3, long a4, long a5);
	/* Called by fork with the parent's and the child's state words (four
	 * words each; the child's start zeroed).  The mode copies into child what
	 * the child should inherit.  On a negative return the mode frees what it
	 * allocated and leaves child unchanged.  NULL: the child inherits nothing. */
	int (*fork)(const uint64_t *parent, uint64_t *child);
};

int ulx_compat_register(const struct ulx_compat *mode);

/* A bolt may add to a mode another bolt declared, without changing its
 * syscall handler.  The handler is called instead of the mode's handler for
 * system call nr, from any process in the mode; it returns the result.  The
 * mode must already be registered, so the bolt that extends it loads after
 * the bolt that declares it.  Returns 0, or -1 if the mode is unknown, nr
 * already has an extension, or the table is full.  An extension lasts as long
 * as the bolt that made it, and blocks that bolt's unload while any process
 * is in the mode. */
typedef long (*ulx_compat_ext_fn)(long a0, long a1, long a2,
				  long a3, long a4, long a5);
int ulx_compat_extend(const char *mode, long nr, ulx_compat_ext_fn fn);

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
int      ulx_map_zero_in(uint64_t cr3, uint64_t va, size_t len);
/* Random bytes from the kernel's generator (random.c); always succeeds. */
int      ulx_random_bytes(void *buf, size_t len);
int      ulx_user_unmap(uint64_t va, size_t len);
int      ulx_proc_set_fs_base(uint64_t base);
uint64_t ulx_proc_fs_base(void);
uint64_t *ulx_proc_state(void);
__noreturn void ulx_proc_exit(int status);

/* Threads.  ulx_proc_clone makes a thread from the system call in progress:
 * it resumes at the same instruction with rax 0, rsp child_sp and FS base
 * tls, and shares the caller's address space.  It returns the new pid, or a
 * negative error.  ulx_proc_end_sharers makes every other thread of the
 * caller's address space stop for good (exit_group).
 *
 * ulx_proc_wait blocks the caller on (address space, va) until ulx_proc_wake
 * names the same key, or until the tick count reaches deadline (0: never).
 * It returns 1 when woken and 0 when the deadline passed.  The caller checks
 * its condition before calling, and no other process runs in between.
 * ulx_ticks counts timer ticks (100 per second) since boot. */
int      ulx_proc_clone(uint64_t child_sp, uint64_t tls);
int      ulx_proc_fork(void);     /* a child process, pid to the parent; see proc.c */
int      ulx_proc_exec(const void *image, size_t len,
		       const struct ulx_exec_args *args);   /* 0 or negative; see proc.c */
void     ulx_proc_end_sharers(int status);
int      ulx_proc_wait(uint64_t va, uint64_t deadline);
/* The key a parent waits on for its children: ulx_proc_wait(ULX_WAIT_CHILDREN, 0)
 * returns when one of them exits.  ulx_proc_wait_child(pid, &status, peek)
 * looks for an exited child of the caller (see proc.c). */
#define ULX_WAIT_CHILDREN ((uint64_t)-1)
int      ulx_proc_wait_child(int pid, int *status, int peek);
int      ulx_proc_wake(uint64_t va, int max);
void     ulx_proc_yield(void);
uint64_t ulx_ticks(void);

#endif /* ULX_MODULE_H */
