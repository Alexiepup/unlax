// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * vm.c - x86_64 page tables.
 *
 * Every address space has its own PML4.  Entries 256..511 (the kernel
 * half) are copied from the boot PML4, so all address spaces share the
 * same kernel mappings through the same PDPTs.  User mappings are made in
 * PML4 entries 0..255 with 4 KiB pages.
 *
 * Kernel modules live in the window starting at MODULE_BASE.  Its page
 * tables are created on first use inside the shared kernel PDPT, so a
 * module becomes visible in every address space at once.
 *
 * Once a process address space is active, the low identity map is gone:
 * the kernel only touches physical memory through the direct map.
 */
#include <ulx/kernel.h>
#include "kern.h"
#include <ulx/arch.h>

#define PML4_IDX(v) (((v) >> 39) & 511)
#define PDPT_IDX(v) (((v) >> 30) & 511)
#define PD_IDX(v)   (((v) >> 21) & 511)
#define PT_IDX(v)   (((v) >> 12) & 511)

/* Defined in arch/x86_64/boot.S, in low physical memory. */
extern uint8_t boot_pml4[];

uint64_t vm_kernel_pml4(void)
{
	return (uint64_t)(uintptr_t)boot_pml4;
}

static uint64_t *table(uint64_t pa)
{
	return PHYS_TO_VIRT(pa);
}

/* Return the page table (PT) that maps `virt`, creating missing levels.
 * `user` makes every intermediate level user-accessible too. */
static uint64_t *walk(uint64_t pml4_pa, uint64_t virt, bool user)
{
	uint64_t *level = table(pml4_pa);
	uint64_t idx[3] = { PML4_IDX(virt), PDPT_IDX(virt), PD_IDX(virt) };

	for (int i = 0; i < 3; i++) {
		uint64_t *e = &level[idx[i]];

		if (!(*e & PTE_P)) {
			uint64_t pa = pmm_alloc_zeroed();
			if (!pa)
				return NULL;
			*e = pa | PTE_P | PTE_W | (user ? PTE_U : 0);
		} else if (user) {
			*e |= PTE_U;
		}
		if (*e & PTE_PS)            /* 2 MiB page: cannot descend */
			return NULL;
		level = table(*e & PTE_ADDR);
	}
	return level;
}

int vm_map(uint64_t pml4_pa, uint64_t virt, uint64_t phys, uint64_t flags)
{
	uint64_t *pt = walk(pml4_pa, virt, flags & PTE_U);

	if (!pt)
		return -1;
	pt[PT_IDX(virt)] = (phys & PTE_ADDR) | PTE_P | flags;
	__asm__ volatile("invlpg (%0)" : : "r"(virt) : "memory");
	return 0;
}

/* Physical address backing `virt`, or 0 if it is not mapped. */
uint64_t vm_translate(uint64_t pml4_pa, uint64_t virt)
{
	uint64_t *level = table(pml4_pa);
	uint64_t idx[3] = { PML4_IDX(virt), PDPT_IDX(virt), PD_IDX(virt) };

	for (int i = 0; i < 3; i++) {
		uint64_t e = level[idx[i]];
		if (!(e & PTE_P) || (e & PTE_PS))
			return 0;
		level = table(e & PTE_ADDR);
	}
	if (!(level[PT_IDX(virt)] & PTE_P))
		return 0;
	return (level[PT_IDX(virt)] & PTE_ADDR) | (virt & 0xfff);
}

uint64_t vm_new_address_space(void)
{
	uint64_t pa = pmm_alloc_zeroed();
	uint64_t *pml4;
	const uint64_t *kpml4 = table(vm_kernel_pml4());

	if (!pa)
		return 0;
	pml4 = table(pa);
	for (int i = 256; i < 512; i++)
		pml4[i] = kpml4[i];
	return pa;
}

void vm_switch(uint64_t pml4_pa)
{
	write_cr3(pml4_pa);
}

/* Allocate one zeroed user page at `virt` in the given address space. */
int vm_map_user_page(uint64_t pml4_pa, uint64_t virt, uint64_t *out_pa)
{
	uint64_t pa = pmm_alloc_zeroed();

	if (!pa)
		return -1;
	if (vm_map(pml4_pa, virt, pa, PTE_U | PTE_W) < 0) {
		pmm_free(pa);
		return -1;
	}
	if (out_pa)
		*out_pa = pa;
	return 0;
}

/* Remove the mapping of one page; returns the frame it used to point to. */
uint64_t vm_unmap(uint64_t pml4_pa, uint64_t virt)
{
	uint64_t *level = table(pml4_pa);
	uint64_t idx[3] = { PML4_IDX(virt), PDPT_IDX(virt), PD_IDX(virt) };
	uint64_t pa;

	for (int i = 0; i < 3; i++) {
		uint64_t e = level[idx[i]];
		if (!(e & PTE_P) || (e & PTE_PS))
			return 0;
		level = table(e & PTE_ADDR);
	}
	if (!(level[PT_IDX(virt)] & PTE_P))
		return 0;
	pa = level[PT_IDX(virt)] & PTE_ADDR;
	level[PT_IDX(virt)] = 0;
	__asm__ volatile("invlpg (%0)" : : "r"(virt) : "memory");
	return pa;
}

/* Free a table at `level` (3 = PDPT, 2 = PD, 1 = PT) and everything under it.
 * Leaves are user frames and are freed, except device mappings, which
 * belong to hardware. */
static void free_table(uint64_t pa, int level)
{
	uint64_t *t = table(pa);

	for (int i = 0; i < 512; i++) {
		uint64_t e = t[i];

		if (!(e & PTE_P))
			continue;
		if (level == 1) {
			if (!(e & PTE_DEV))
				pmm_free(e & PTE_ADDR);
		} else if (!(e & PTE_PS)) {
			free_table(e & PTE_ADDR, level - 1);
		}
	}
	pmm_free(pa);
}

/* Free every user-half mapping and table of an address space, then the
 * PML4 itself.  The kernel half is shared, so it is not touched. */
void vm_destroy(uint64_t pml4_pa)
{
	uint64_t *pml4 = table(pml4_pa);

	for (int i = 0; i < 256; i++) {
		if (pml4[i] & PTE_P)
			free_table(pml4[i] & PTE_ADDR, 3);
	}
	pmm_free(pml4_pa);
}

/* Map a fresh frame at va in dst, holding a copy of the leaf's page. */
static int copy_leaf(uint64_t dst, uint64_t va, uint64_t leaf)
{
	uint64_t pa = pmm_alloc();

	if (!pa)
		return -1;
	memcpy(PHYS_TO_VIRT(pa), PHYS_TO_VIRT(leaf & PTE_ADDR), PAGE_SIZE);
	if (vm_map(dst, va, pa, leaf & 0xfff) < 0) {
		pmm_free(pa);
		return -1;
	}
	return 0;
}

/* Copy the first `count` entries of the table at pa.  shift is where this
 * table's index sits in a virtual address: 39 for the PML4, 12 for a PT. */
static int copy_table(uint64_t dst, uint64_t pa, uint64_t va,
		      unsigned shift, unsigned count)
{
	const uint64_t *t = table(pa);

	for (unsigned i = 0; i < count; i++) {
		uint64_t e = t[i];
		uint64_t v = va | ((uint64_t)i << shift);

		if (!(e & PTE_P))
			continue;
		if (shift == 12) {
			if ((e & PTE_DEV) || copy_leaf(dst, v, e) < 0)
				return -1;
		} else if ((e & PTE_PS) ||
			   copy_table(dst, e & PTE_ADDR, v, shift - 9, 512) < 0) {
			return -1;
		}
	}
	return 0;
}

/* Give dst its own copy of every user page of src, at the same addresses
 * with the same flags.  Device mappings cannot be copied, and -1 is also
 * returned when memory runs out; dst is then partly filled, and the caller
 * destroys it. */
int vm_copy_user(uint64_t dst_pml4, uint64_t src_pml4)
{
	return copy_table(dst_pml4, src_pml4, 0, 39, 256);
}

/* ---- kernel module window ---- */

static uint64_t module_next = MODULE_BASE;

void *vm_alloc_module_pages(size_t npages)
{
	uint64_t base = module_next;

	if (base + npages * PAGE_SIZE > MODULE_LIMIT)
		return NULL;
	for (size_t i = 0; i < npages; i++) {
		uint64_t pa = pmm_alloc_zeroed();
		if (!pa)
			return NULL;
		if (vm_map(vm_kernel_pml4(), base + i * PAGE_SIZE, pa, PTE_W) < 0)
			return NULL;
	}
	module_next = base + npages * PAGE_SIZE;
	return (void *)(uintptr_t)base;
}

/* ---- device window ----
 *
 * Device registers are mapped uncached (cache-disable, write-through) at
 * DEVICE_BASE.  The frames are not RAM: they are marked PTE_DEV, so tearing
 * down an address space never returns them to the allocator.  Like the
 * module window, the window lives in the shared kernel half. */

static uint64_t device_next = DEVICE_BASE;

void *vm_map_device(uint64_t phys, uint64_t len)
{
	uint64_t first = ALIGN_DOWN(phys, PAGE_SIZE);
	uint64_t last = ALIGN_UP(phys + len, PAGE_SIZE);
	uint64_t base = device_next;

	if (len == 0 || phys + len < phys || last - first > DEVICE_LIMIT - base)
		return NULL;
	for (uint64_t pa = first; pa < last; pa += PAGE_SIZE) {
		if (vm_map(vm_kernel_pml4(), device_next, pa,
			   PTE_W | PTE_PCD | PTE_PWT | PTE_DEV) < 0)
			return NULL;
		device_next += PAGE_SIZE;
	}
	return (void *)(uintptr_t)(base + (phys - first));
}

