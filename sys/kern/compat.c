// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * compat.c - compatibility modes.
 *
 * A bolt declares a mode with ulx_compat_register() while it loads.  A
 * process joins a mode only through its boot manifest (name@compat=MODE),
 * never on its own.  From then on the mode's loader builds the process's
 * address space, and the mode's syscall handler receives every system call
 * the process makes.  The core table is not consulted for that process.
 *
 * A mode belongs to the bolt that declared it.  While any process is in the
 * mode, that bolt cannot be unloaded (ULX_EBUSY).
 *
 * The functions at the bottom are the helpers a mode may use.  They act on
 * the calling process, which is the one whose system call is being handled.
 */
#include <ulx/kernel.h>
#include "kern.h"

#define COMPAT_SLOTS 4
#define COMPAT_EXTS  16

struct compat_slot {
	bool              used;
	const void       *owner;          /* the module that declared the mode */
	struct ulx_compat mode;
};

static struct compat_slot slots[COMPAT_SLOTS];

/* Extensions: a bolt's handler for one system call of a mode. */
struct compat_ext {
	bool                used;
	const void         *owner;       /* the module that made it */
	const struct ulx_compat *mode;   /* the slot's mode, by address */
	long                nr;
	ulx_compat_ext_fn   fn;
};

static struct compat_ext exts[COMPAT_EXTS];

int ulx_compat_register(const struct ulx_compat *mode)
{
	const void *owner = module_loading_owner();
	struct compat_slot *free_slot = NULL;

	if (module_loading_kind() != ULX_BOLT || !owner)
		return -1;
	if (!mode || !mode->name || !mode->name[0] || !mode->syscall ||
	    strlen(mode->name) >= ULX_MODULE_NAME_MAX)
		return -1;

	for (unsigned i = 0; i < COMPAT_SLOTS; i++) {
		struct compat_slot *s = &slots[i];

		if (s->used) {
			if (strcmp(s->mode.name, mode->name) == 0)
				return -1;
		} else if (!free_slot) {
			free_slot = s;
		}
	}
	if (!free_slot)
		return -1;

	free_slot->used = true;
	free_slot->owner = owner;
	free_slot->mode = *mode;
	kinfo("compat mode '%s' registered\n", mode->name);
	return 0;
}

/* name is not NUL-terminated; n is its length from the manifest. */
const struct ulx_compat *compat_find(const char *name, size_t n)
{
	for (unsigned i = 0; i < COMPAT_SLOTS; i++) {
		const struct compat_slot *s = &slots[i];

		if (s->used && strncmp(s->mode.name, name, n) == 0 &&
		    s->mode.name[n] == '\0')
			return &s->mode;
	}
	return NULL;
}

int ulx_compat_extend(const char *name, long nr, ulx_compat_ext_fn fn)
{
	const void *owner = module_loading_owner();
	const struct ulx_compat *mode;
	struct compat_ext *free_ext = NULL;

	if (module_loading_kind() != ULX_BOLT || !owner || !fn || !name)
		return -1;
	mode = compat_find(name, strlen(name));
	if (!mode)
		return -1;
	for (unsigned i = 0; i < COMPAT_EXTS; i++) {
		struct compat_ext *e = &exts[i];

		if (e->used) {
			if (e->mode == mode && e->nr == nr)
				return -1;
		} else if (!free_ext) {
			free_ext = e;
		}
	}
	if (!free_ext)
		return -1;
	free_ext->used = true;
	free_ext->owner = owner;
	free_ext->mode = mode;
	free_ext->nr = nr;
	free_ext->fn = fn;
	return 0;
}

ulx_compat_ext_fn compat_extension(const struct ulx_compat *mode, long nr)
{
	for (unsigned i = 0; i < COMPAT_EXTS; i++) {
		const struct compat_ext *e = &exts[i];

		if (e->used && e->mode == mode && e->nr == nr)
			return e->fn;
	}
	return NULL;
}

void compat_drop_owner(const void *owner)
{
	for (unsigned i = 0; i < COMPAT_SLOTS; i++) {
		if (slots[i].used && slots[i].owner == owner)
			memset(&slots[i], 0, sizeof(slots[i]));
	}
	for (unsigned i = 0; i < COMPAT_EXTS; i++) {
		if (exts[i].used && exts[i].owner == owner)
			memset(&exts[i], 0, sizeof(exts[i]));
	}
}

/* A mode is busy while any process runs in it, a zombie included: the
 * zombie's address space still uses the mode's loader and handler. */
int compat_owner_busy(const void *owner)
{
	for (unsigned i = 0; i < COMPAT_SLOTS; i++) {
		const struct compat_slot *s = &slots[i];

		if (!s->used || s->owner != owner)
			continue;
		for (int j = 0; j < MAX_PROCS; j++) {
			if (procs[j].state != PROC_UNUSED && procs[j].compat == &s->mode)
				return 1;
		}
	}
	/* An extension is in use by the processes of its mode. */
	for (unsigned i = 0; i < COMPAT_EXTS; i++) {
		const struct compat_ext *e = &exts[i];

		if (!e->used || e->owner != owner)
			continue;
		for (int j = 0; j < MAX_PROCS; j++) {
			if (procs[j].state != PROC_UNUSED && procs[j].compat == e->mode)
				return 1;
		}
	}
	return 0;
}

/* ---- helpers for modes ---- */

int ulx_proc_load_elf(uint64_t cr3, const void *image, size_t len, uint64_t *entry)
{
	return proc_load_elf(cr3, image, len, entry);
}

/* Map len bytes at va (page aligned) as fresh user memory and fill them. */
int ulx_map_user_data(uint64_t cr3, uint64_t va, const void *src, size_t len)
{
	const uint8_t *s = src;

	if (va & (PAGE_SIZE - 1) || va >= USER_LIMIT || len > USER_LIMIT - va)
		return -1;
	for (size_t off = 0; off < len; off += PAGE_SIZE) {
		size_t n = len - off < PAGE_SIZE ? len - off : PAGE_SIZE;
		uint64_t pa = 0;

		if (vm_map_user_page(cr3, va + off, &pa) < 0)
			return -1;
		memcpy(PHYS_TO_VIRT(pa), s + off, n);
	}
	return 0;
}

void ulx_console_write(const void *buf, size_t len)
{
	const char *s = buf;

	for (size_t i = 0; i < len; i++)
		console_putc(s[i]);
}

/* Copy into a process's address space, which need not be the running one. */
int ulx_write_user(uint64_t cr3, uint64_t va, const void *src, size_t len)
{
	const uint8_t *s = src;

	if (va >= USER_LIMIT || len > USER_LIMIT - va)
		return -1;
	while (len) {
		uint64_t pa = vm_translate(cr3, va);
		size_t chunk = PAGE_SIZE - (va & (PAGE_SIZE - 1));

		if (!pa)
			return -1;
		if (chunk > len)
			chunk = len;
		memcpy(PHYS_TO_VIRT(pa), s, chunk);
		s += chunk;
		va += chunk;
		len -= chunk;
	}
	return 0;
}

/* Make the pages covering [va, va+len) present in address space cr3.  New
 * pages are zeroed; pages already present are left as they are. */
int ulx_map_zero_in(uint64_t cr3, uint64_t va, size_t len)
{
	uint64_t end;

	if (va >= USER_LIMIT || len > USER_LIMIT - va)
		return -1;
	end = ALIGN_UP(va + len, PAGE_SIZE);
	for (uint64_t a = va & ~(uint64_t)(PAGE_SIZE - 1); a < end; a += PAGE_SIZE) {
		if (vm_translate(cr3, a))
			continue;
		if (vm_map_user_page(cr3, a, NULL) < 0)
			return -1;
	}
	return 0;
}

/* The same, in the calling process. */
int ulx_user_map_zero(uint64_t va, size_t len)
{
	return ulx_map_zero_in(cur_proc->cr3, va, len);
}

/* Unmap the pages covering [va, va+len) in the calling process and free them. */
int ulx_user_unmap(uint64_t va, size_t len)
{
	uint64_t end;

	if (va >= USER_LIMIT || len > USER_LIMIT - va)
		return -1;
	end = ALIGN_UP(va + len, PAGE_SIZE);
	for (uint64_t a = va & ~(uint64_t)(PAGE_SIZE - 1); a < end; a += PAGE_SIZE) {
		uint64_t pa = vm_unmap(cur_proc->cr3, a);

		if (pa)
			pmm_free(pa);
	}
	return 0;
}

/* The thread pointer.  It is saved with the process and reloaded on switch. */
int ulx_proc_set_fs_base(uint64_t base)
{
	if (base >= USER_LIMIT)
		return -1;
	cur_proc->fs_base = base;
	arch_set_fs_base(base);
	return 0;
}

uint64_t ulx_proc_fs_base(void)
{
	return cur_proc->fs_base;
}

/* Scratch words that belong to the calling process's compatibility mode. */
uint64_t *ulx_proc_state(void)
{
	return cur_proc->cstate;
}

int ulx_current_pid(void)
{
	return cur_proc->pid;
}

__noreturn void ulx_proc_exit(int status)
{
	proc_exit(status);
}

/* Threads.  A thread shares the caller's address space; see proc.c. */
int ulx_proc_clone(uint64_t child_sp, uint64_t tls)
{
	return proc_clone_thread(child_sp, tls);
}

void ulx_proc_end_sharers(int status)
{
	proc_end_sharers(status);
}

int ulx_proc_wait(uint64_t va, uint64_t deadline)
{
	return proc_wait(va, deadline);
}

int ulx_proc_wake(uint64_t va, int max)
{
	return proc_wake_key(va, max);
}

void ulx_proc_yield(void)
{
	sched_yield();
}

uint64_t ulx_ticks(void)
{
	return sched_ticks;
}
