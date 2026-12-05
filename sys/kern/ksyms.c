// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * ksyms.c - the kernel's exported symbol table.
 *
 * Bolts and drivers can only call what is listed here.  Each entry lands
 * in the .ksyms section, which the linker script collects between
 * __ksyms_start and __ksyms_end.  Adding a function to the module API is
 * a matter of adding one KSYM() line.
 */
#include <ulx/kernel.h>
#include <ulx/module.h>
#include "kern.h"

struct ksym {
	const char *name;
	uintptr_t   addr;
};

#define KSYM(f) \
	static const struct ksym ksym_##f __used __section(".ksyms") = \
		{ #f, (uintptr_t)&f }

extern struct ksym __ksyms_start[];
extern struct ksym __ksyms_end[];

/* ---- module-facing wrappers with the ulx_ names ---- */

int ulx_irq_attach(unsigned irq, ulx_irq_handler_fn fn, void *arg)
{
	int rc = irq_kernel_attach(irq, fn, arg);

	if (rc == 0)
		module_note_irq(irq);
	return rc;
}

void ulx_irq_enable(unsigned irq)
{
	irq_enable_line(irq);
}

void *ulx_alloc_pages(size_t npages)
{
	uint64_t pa = pmm_alloc_contig(npages);

	if (!pa)
		return NULL;
	memset(PHYS_TO_VIRT(pa), 0, npages * PAGE_SIZE);
	return PHYS_TO_VIRT(pa);
}

void ulx_free_pages(void *p, size_t npages)
{
	uint64_t pa = VIRT_TO_PHYS(p);

	for (size_t i = 0; i < npages; i++)
		pmm_free(pa + i * PAGE_SIZE);
}

KSYM(kprintf);
KSYM(kputs);
KSYM(panic);
KSYM(kexit);
KSYM(memcpy);
KSYM(memset);
KSYM(memmove);
KSYM(memcmp);
KSYM(strlen);
KSYM(strcmp);
KSYM(strncmp);
KSYM(strncpy);
KSYM(ulx_syscall_register);
KSYM(ulx_irq_attach);
KSYM(ulx_irq_enable);
KSYM(ulx_alloc_pages);
KSYM(ulx_free_pages);
KSYM(ulx_compat_register);
KSYM(ulx_compat_extend);
KSYM(ulx_user_copy_in);
KSYM(ulx_user_copy_out);
KSYM(ulx_proc_load_elf);
KSYM(ulx_map_user_data);
KSYM(ulx_console_write);
KSYM(ulx_proc_exit);
KSYM(ulx_proc_clone);
KSYM(ulx_proc_fork);
KSYM(ulx_proc_exec);
KSYM(ulx_proc_end_sharers);
KSYM(ulx_proc_wait);
KSYM(ulx_proc_wake);
KSYM(ulx_proc_wait_child);
KSYM(ulx_proc_yield);
KSYM(ulx_ticks);
KSYM(ulx_current_pid);
KSYM(ulx_write_user);
KSYM(ulx_user_map_zero);
KSYM(ulx_map_zero_in);
KSYM(ulx_random_bytes);
KSYM(ulx_user_unmap);
KSYM(ulx_proc_set_fs_base);
KSYM(ulx_proc_fs_base);
KSYM(ulx_proc_state);
KSYM(ulx_pci_find);
KSYM(ulx_pci_enable);
KSYM(ulx_pci_map_bar);
KSYM(ulx_block_register);
KSYM(ulx_block_unregister);
KSYM(ulx_block_lookup);
KSYM(ulx_block_read);
KSYM(ulx_block_write);
KSYM(ulx_block_flush);
KSYM(ulx_volume_mount);
KSYM(ulx_volume_resolve);
KSYM(ulx_volume_stat);
KSYM(ulx_volume_read);
KSYM(ulx_volume_readdir);

uintptr_t ksym_lookup(const char *name)
{
	for (const struct ksym *s = __ksyms_start; s < __ksyms_end; s++) {
		if (!strcmp(s->name, name))
			return s->addr;
	}
	return 0;
}
