// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * module.c - loads bolts and drivers: relocatable ELF64 objects (ET_REL).
 *
 * The loader does what a static linker does for a single object file:
 *   1. place every SHF_ALLOC section in the module window (MODULE_BASE),
 *   2. resolve symbols: section-relative ones locally, undefined ones
 *      against the kernel export table (kern/ksyms.c),
 *   3. apply the RELA relocations for the x86_64 types the compiler emits,
 *   4. find the `.ulx_module` descriptor, check its kind, and call init().
 *
 * A module that needs a symbol the kernel does not export is refused.
 */
#include <ulx/kernel.h>
#include <ulx/elf.h>
#include <ulx/module.h>
#include "kern.h"

#define MODULE_MAX_SECTIONS 128

static int loading_kind;                    /* kind of the module in init() */
static uint64_t secaddr[MODULE_MAX_SECTIONS];

/* What each loaded module owns, so unloading can undo exactly that. */
#define MODULE_TABLE    32
#define MODULE_MAX_SYS  16

struct loaded_module {
	bool      used;
	char      name[ULX_MODULE_NAME_MAX];
	int       kind;
	void    (*exit)(void);
	uint64_t  area;                       /* first page in the module window */
	size_t    npages;
	int       sys[MODULE_MAX_SYS];        /* syscall numbers it registered   */
	unsigned  nsys;
	uint16_t  irqs;                       /* IRQ lines it attached           */
};

static struct loaded_module loaded[MODULE_TABLE];
static struct loaded_module *loading;     /* the module whose init() runs now */

int module_loading_kind(void)
{
	return loading_kind;
}

const void *module_loading_owner(void)
{
	return loading;
}

void module_note_syscall(int nr)
{
	if (loading && loading->nsys < MODULE_MAX_SYS)
		loading->sys[loading->nsys++] = nr;
}

void module_note_irq(unsigned irq)
{
	if (loading && irq < 16)
		loading->irqs |= (uint16_t)(1u << irq);
}

static void free_area(uint64_t area, size_t npages)
{
	for (size_t i = 0; i < npages; i++) {
		uint64_t pa = vm_unmap(vm_kernel_pml4(), area + i * PAGE_SIZE);
		if (pa)
			pmm_free(pa);
	}
}

/* Undo everything a module did and forget it. */
static void module_release(struct loaded_module *m)
{
	block_drop_owner(m);
	compat_drop_owner(m);
	for (unsigned i = 0; i < m->nsys; i++)
		syscall_bolt_unregister(m->sys[i]);
	for (unsigned irq = 0; irq < 16; irq++) {
		if (m->irqs & (1u << irq))
			irq_kernel_detach(irq);
	}
	free_area(m->area, m->npages);
	memset(m, 0, sizeof(*m));
}

/* Unload a loaded module by name: its exit(), then release everything. */
int module_unload(const char *name)
{
	for (unsigned i = 0; i < MODULE_TABLE; i++) {
		struct loaded_module *m = &loaded[i];

		if (!m->used || strcmp(m->name, name) != 0)
			continue;
		if (block_owner_busy(m)) {
			kwarn("module '%s' owns a block device\n", m->name);
			return ULX_EBUSY;
		}
		if (compat_owner_busy(m)) {
			kwarn("module '%s' is in use by a process\n", m->name);
			return ULX_EBUSY;
		}
		if (m->exit)
			m->exit();
		kinfo("unloaded %s '%s'\n",
		      m->kind == ULX_BOLT ? "bolt" : "driver", m->name);
		module_release(m);
		return 0;
	}
	return ULX_ENOENT;
}

uintptr_t ksym_lookup(const char *name);     /* kern/ksyms.c */

static const struct elf64_shdr *shdr_at(const uint8_t *base, size_t len,
					const struct elf64_ehdr *eh,
					unsigned idx)
{
	if (idx >= eh->e_shnum)
		return NULL;
	if (eh->e_shoff > len || eh->e_shnum * sizeof(struct elf64_shdr) > len - eh->e_shoff)
		return NULL;
	return (const void *)(base + eh->e_shoff + idx * sizeof(struct elf64_shdr));
}

static const char *sec_name(const uint8_t *base, const struct elf64_ehdr *eh,
			    const struct elf64_shdr *shstr, const struct elf64_shdr *s)
{
	return (const char *)base + shstr->sh_offset + s->sh_name;
}

/* Resolve symbol `idx` of the module's symbol table to an address. */
static int resolve(const uint8_t *base, size_t len, const struct elf64_ehdr *eh,
		   const struct elf64_sym *syms, const char *strtab,
		   unsigned idx, uint64_t *out)
{
	const struct elf64_sym *s = &syms[idx];

	if (idx == 0) {
		*out = 0;
		return 0;
	}
	if (s->st_shndx == SHN_UNDEF) {
		const char *name = strtab + s->st_name;
		uintptr_t addr = ksym_lookup(name);

		if (!addr) {
			kwarn("module: undefined kernel symbol '%s'\n", name);
			return -1;
		}
		*out = addr;
		return 0;
	}
	if (s->st_shndx == SHN_ABS) {
		*out = s->st_value;
		return 0;
	}
	if (s->st_shndx >= eh->e_shnum || s->st_shndx == SHN_COMMON ||
	    secaddr[s->st_shndx] == 0) {
		kwarn("module: symbol '%s' has no allocated section\n",
		      strtab + s->st_name);
		return -1;
	}
	*out = secaddr[s->st_shndx] + s->st_value;
	(void)base; (void)len;
	return 0;
}

static int apply_rela(uint64_t target_addr_base, const struct elf64_rela *r,
		      const struct elf64_sym *syms, const char *strtab,
		      const uint8_t *base, size_t len, const struct elf64_ehdr *eh)
{
	uint64_t P = target_addr_base + r->r_offset;
	uint64_t S, A = (uint64_t)r->r_addend;
	uint32_t type = ELF64_R_TYPE(r->r_info);
	unsigned sym = (unsigned)ELF64_R_SYM(r->r_info);

	if (type == R_X86_64_NONE)
		return 0;
	if (resolve(base, len, eh, syms, strtab, sym, &S) < 0)
		return -1;

	switch (type) {
	case R_X86_64_64:
		*(uint64_t *)P = S + A;
		break;
	case R_X86_64_PC64:
		*(uint64_t *)P = S + A - P;
		break;
	case R_X86_64_PC32:
	case R_X86_64_PLT32: {
		int64_t v = (int64_t)(S + A - P);
		if (v != (int32_t)v) {
			kwarn("module: PC32 relocation out of range\n");
			return -1;
		}
		*(int32_t *)P = (int32_t)v;
		break;
	}
	case R_X86_64_32S: {
		int64_t v = (int64_t)(S + A);
		if (v != (int32_t)v) {
			kwarn("module: 32S relocation out of range\n");
			return -1;
		}
		*(int32_t *)P = (int32_t)v;
		break;
	}
	case R_X86_64_32: {
		uint64_t v = S + A;
		if (v != (uint32_t)v) {
			kwarn("module: 32 relocation out of range\n");
			return -1;
		}
		*(uint32_t *)P = (uint32_t)v;
		break;
	}
	default:
		kwarn("module: unsupported relocation type %u\n", type);
		return -1;
	}
	return 0;
}

int module_load(const char *name, const void *obj, size_t len, int want_kind)
{
	const uint8_t *base = obj;
	const struct elf64_ehdr *eh = obj;
	const struct elf64_shdr *shstr, *symtab_sh = NULL, *strtab_sh = NULL;
	const struct elf64_sym *syms = NULL;
	const char *strtab = NULL;
	const struct ulx_module *desc = NULL;
	uint64_t total = 0, area_base;
	size_t npages;
	struct loaded_module *m;
	unsigned slot;
	int rc;

	if (len < sizeof(*eh) || memcmp(eh->e_ident, ELFMAG, 4) != 0 ||
	    eh->e_type != ET_REL || eh->e_machine != EM_X86_64 ||
	    eh->e_shnum == 0 || eh->e_shnum > MODULE_MAX_SECTIONS) {
		kwarn("module %s: not a relocatable x86_64 object\n", name);
		return -1;
	}
	shstr = shdr_at(base, len, eh, eh->e_shstrndx);
	if (!shstr) {
		kwarn("module %s: bad section table\n", name);
		return -1;
	}

	/* 1. size and place the allocated sections */
	for (unsigned i = 0; i < eh->e_shnum; i++) {
		const struct elf64_shdr *s = shdr_at(base, len, eh, i);
		if (!s)
			return -1;
		secaddr[i] = 0;
		if (!(s->sh_flags & SHF_ALLOC))
			continue;
		uint64_t al = s->sh_addralign ? s->sh_addralign : 1;
		total = ALIGN_UP(total, al) + s->sh_size;
	}
	npages = (ALIGN_UP(total, PAGE_SIZE) / PAGE_SIZE);
	if (npages == 0)
		npages = 1;
	area_base = (uint64_t)(uintptr_t)vm_alloc_module_pages(npages);
	if (!area_base) {
		kwarn("module %s: out of module address space\n", name);
		return -1;
	}

	uint64_t off = 0;
	for (unsigned i = 0; i < eh->e_shnum; i++) {
		const struct elf64_shdr *s = shdr_at(base, len, eh, i);
		uint64_t al = s->sh_addralign ? s->sh_addralign : 1;
		if (!(s->sh_flags & SHF_ALLOC))
			continue;
		off = ALIGN_UP(off, al);
		secaddr[i] = area_base + off;
		if (s->sh_type != SHT_NOBITS) {
			if (s->sh_offset > len || s->sh_size > len - s->sh_offset) {
				kwarn("module %s: section out of file\n", name);
				return -1;
			}
			memcpy((void *)(uintptr_t)secaddr[i], base + s->sh_offset, s->sh_size);
		}
		off += s->sh_size;
	}

	/* 2. symbol table (one per object; the compiler always emits it) */
	for (unsigned i = 0; i < eh->e_shnum; i++) {
		const struct elf64_shdr *s = shdr_at(base, len, eh, i);
		if (s->sh_type == SHT_SYMTAB) {
			symtab_sh = s;
			break;
		}
	}
	if (symtab_sh) {
		strtab_sh = shdr_at(base, len, eh, symtab_sh->sh_link);
		if (!strtab_sh || symtab_sh->sh_offset > len ||
		    symtab_sh->sh_size > len - symtab_sh->sh_offset)
			return -1;
		syms = (const void *)(base + symtab_sh->sh_offset);
		strtab = (const char *)(base + strtab_sh->sh_offset);
	}

	/* 3. relocations for every allocated section */
	for (unsigned i = 0; i < eh->e_shnum; i++) {
		const struct elf64_shdr *rs = shdr_at(base, len, eh, i);
		if (rs->sh_type != SHT_RELA)
			continue;
		if (rs->sh_info >= eh->e_shnum || secaddr[rs->sh_info] == 0)
			continue;
		if (rs->sh_offset > len || rs->sh_size > len - rs->sh_offset)
			return -1;
		const struct elf64_rela *r = (const void *)(base + rs->sh_offset);
		size_t nrel = rs->sh_size / sizeof(*r);
		for (size_t k = 0; k < nrel; k++) {
			if (apply_rela(secaddr[rs->sh_info], &r[k], syms, strtab,
				       base, len, eh) < 0)
				return -1;
		}
	}

	/* 4. the descriptor */
	for (unsigned i = 0; i < eh->e_shnum; i++) {
		const struct elf64_shdr *s = shdr_at(base, len, eh, i);
		if (strcmp(sec_name(base, eh, shstr, s), ".ulx_module") == 0) {
			desc = (const void *)(uintptr_t)secaddr[i];
			break;
		}
	}
	if (!desc || desc->magic != ULX_MODULE_MAGIC) {
		kwarn("module %s: no ULX_MODULE descriptor\n", name);
		return -1;
	}
	if (desc->kind != (uint32_t)want_kind) {
		kwarn("module %s: descriptor kind %u, initrd says %d\n",
		      name, desc->kind, want_kind);
		return -1;
	}

	/* 5. record the module, then run init with its kind visible to the API */
	for (unsigned i = 0; i < MODULE_TABLE; i++) {
		if (loaded[i].used && strcmp(loaded[i].name, desc->name) == 0) {
			kwarn("module %s: '%s' is already loaded\n", name, desc->name);
			free_area(area_base, npages);
			return -1;
		}
	}
	for (slot = 0; slot < MODULE_TABLE && loaded[slot].used; slot++)
		;
	if (slot == MODULE_TABLE) {
		kwarn("module %s: too many modules\n", name);
		free_area(area_base, npages);
		return -1;
	}
	m = &loaded[slot];
	m->used = true;
	m->kind = (int)desc->kind;
	m->exit = desc->exit;
	m->area = area_base;
	m->npages = npages;
	strncpy(m->name, desc->name, sizeof(m->name) - 1);

	loading = m;
	loading_kind = (int)desc->kind;
	rc = (desc->init && desc->init() != 0) ? -1 : 0;
	loading_kind = 0;
	loading = NULL;

	if (rc != 0) {
		kwarn("module %s: init failed\n", name);
		module_release(m);
		return -1;
	}
	kinfo("loaded %s '%s'\n",
	      desc->kind == ULX_BOLT ? "bolt" : "driver", desc->name);
	return 0;
}
