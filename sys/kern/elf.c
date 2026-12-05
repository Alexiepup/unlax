// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * elf.c - loads a static ET_EXEC program into a fresh address space.
 *
 * Only PT_LOAD segments are used.  Pages are zero-filled first, so the
 * .bss tail (memsz > filesz) comes out zeroed for free.  The program is
 * not relocated: it is linked at a fixed address in USER_CODE_BASE..
 */
#include <ulx/kernel.h>
#include <ulx/elf.h>
#include "kern.h"

static int elf_header_ok(const struct elf64_ehdr *eh, size_t len, uint16_t want_type)
{
	if (len < sizeof(*eh))
		return 0;
	if (memcmp(eh->e_ident, ELFMAG, 4) != 0)
		return 0;
	if (eh->e_ident[EI_CLASS] != ELFCLASS64 || eh->e_ident[5] != ELFDATA2LSB)
		return 0;
	if (eh->e_machine != EM_X86_64 || eh->e_type != want_type)
		return 0;
	if (eh->e_phentsize != sizeof(struct elf64_phdr))
		return 0;
	if (eh->e_phoff > len || eh->e_phnum * sizeof(struct elf64_phdr) > len - eh->e_phoff)
		return 0;
	return 1;
}

int proc_load_elf(uint64_t cr3, const void *image, size_t len, uint64_t *entry)
{
	const struct elf64_ehdr *eh = image;
	const uint8_t *base = image;

	if (!elf_header_ok(eh, len, ET_EXEC))
		return -1;

	for (unsigned i = 0; i < eh->e_phnum; i++) {
		const struct elf64_phdr *ph = (const void *)
			(base + eh->e_phoff + i * sizeof(*ph));

		if (ph->p_type != PT_LOAD)
			continue;
		if (ph->p_offset > len || ph->p_filesz > len - ph->p_offset)
			return -1;
		if (ph->p_memsz < ph->p_filesz)
			return -1;
		if (ph->p_vaddr >= USER_LIMIT || ph->p_memsz > USER_LIMIT - ph->p_vaddr)
			return -1;

		/* map every page the segment touches, once */
		uint64_t first = ALIGN_DOWN(ph->p_vaddr, PAGE_SIZE);
		uint64_t last = ALIGN_UP(ph->p_vaddr + ph->p_memsz, PAGE_SIZE);
		for (uint64_t va = first; va < last; va += PAGE_SIZE) {
			if (!vm_translate(cr3, va) &&
			    vm_map_user_page(cr3, va, NULL) < 0)
				return -1;
		}

		/* copy the file bytes page by page */
		const uint8_t *src = base + ph->p_offset;
		uint64_t va = ph->p_vaddr;
		size_t left = ph->p_filesz;
		while (left) {
			uint64_t pa = vm_translate(cr3, va);
			size_t chunk = PAGE_SIZE - (va & (PAGE_SIZE - 1));

			if (!pa)
				return -1;
			if (chunk > left)
				chunk = left;
			memcpy(PHYS_TO_VIRT(pa), src, chunk);
			src += chunk;
			va += chunk;
			left -= chunk;
		}
	}

	if (eh->e_entry >= USER_LIMIT)
		return -1;
	*entry = eh->e_entry;
	return 0;
}
