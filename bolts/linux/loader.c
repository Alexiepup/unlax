// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * loader.c - the image and the start-up stack.
 *
 * The kernel loads the static ELF image.  This file then builds, on the top
 * stack page, the data a Linux program's _start expects: argc, argv, an empty
 * environment, and the auxiliary vector.  The stack pointer it returns points
 * at argc.
 */
#include "linux.h"

#define AT_NULL      0
#define AT_PHDR      3
#define AT_PHENT     4
#define AT_PHNUM     5
#define AT_PAGESZ    6
#define AT_BASE      7
#define AT_FLAGS     8
#define AT_ENTRY     9
#define AT_UID      11
#define AT_EUID     12
#define AT_GID      13
#define AT_EGID     14
#define AT_PLATFORM 15
#define AT_HWCAP    16
#define AT_CLKTCK   17
#define AT_SECURE   23
#define AT_RANDOM   25
#define AT_EXECFN   31

/* Where a dynamic program's interpreter (its dynamic linker) is placed.  Above
 * the mmap area and below the top of user memory. */
#define INTERP_BASE 0x00007f0000000000ULL
#define MAX_INTERP  (16u << 20)            /* largest interpreter file */

/* The top of the stack holds the AT_PLATFORM string and the AT_RANDOM bytes.
 * The program's strings lie below them, and the word block below those.  See
 * write_start().  The auxiliary vector has AUX_PAIRS pairs, AT_NULL last. */
#define PLATFORM_AT (USER_STACK_TOP - 24)   /* "x86_64", in 8 bytes */
#define RANDOM_AT   (USER_STACK_TOP - 16)   /* 16 bytes */
#define AUX_PAIRS   18

/* Read a whole file from the volume into kernel pages (free them with
 * ulx_free_pages, npages = size in pages).  Used for programs and for their
 * interpreters. */
int lx_read_file(const char *path, uint8_t **out, size_t *len)
{
	struct ulx_volume *v;
	uint64_t ino, size, off = 0;
	uint32_t mode;
	uint8_t *buf;
	size_t npages;

	if (ulx_volume_mount(LX_VOLUME, &v) != 0)
		return -1;
	if (ulx_volume_resolve(v, path, &ino) != 0)
		return -1;
	if (ulx_volume_stat(v, ino, &size, &mode) != 0 || size == 0 || size > MAX_INTERP)
		return -1;
	npages = (size_t)((size + LX_PAGE - 1) / LX_PAGE);
	buf = ulx_alloc_pages(npages);
	if (!buf)
		return -1;
	while (off < size) {
		size_t got = 0;

		if (ulx_volume_read(v, ino, off, buf + off, (size_t)(size - off), &got) != 0 ||
		    got == 0) {
			ulx_free_pages(buf, npages);
			return -1;
		}
		off += got;
	}
	*out = buf;
	*len = (size_t)size;
	return 0;
}

/* Place a dynamic linker (an ET_DYN image) at INTERP_BASE in cr3, and return
 * its entry point.  Its segments are copied from the volume's file. */
static int load_interp(uint64_t cr3, const char *path, uint64_t *entry)
{
	uint8_t *img;
	size_t len, npages;
	const struct elf64_ehdr *eh;
	int rc = -1;

	if (lx_read_file(path, &img, &len) != 0)
		return -1;
	npages = (len + LX_PAGE - 1) / LX_PAGE;
	eh = (const void *)img;
	if (len < sizeof(*eh) || memcmp(eh->e_ident, ELFMAG, 4) != 0 ||
	    eh->e_ident[EI_CLASS] != ELFCLASS64 || eh->e_type != ET_DYN ||
	    eh->e_machine != EM_X86_64 || eh->e_phentsize != sizeof(struct elf64_phdr) ||
	    eh->e_phoff > len || eh->e_phnum * sizeof(struct elf64_phdr) > len - eh->e_phoff)
		goto out;

	for (unsigned i = 0; i < eh->e_phnum; i++) {
		const struct elf64_phdr *ph = (const void *)(img + eh->e_phoff +
						       i * sizeof(*ph));
		uint64_t start, first, last;

		if (ph->p_type != PT_LOAD)
			continue;
		if (ph->p_filesz > ph->p_memsz || ph->p_offset > len ||
		    ph->p_filesz > len - ph->p_offset ||
		    ph->p_vaddr > MAX_INTERP || ph->p_memsz > MAX_INTERP)
			goto out;
		start = INTERP_BASE + ph->p_vaddr;
		first = start & ~(LX_PAGE - 1);
		last = (start + ph->p_memsz + LX_PAGE - 1) & ~(LX_PAGE - 1);
		if (ulx_map_zero_in(cr3, first, (size_t)(last - first)) < 0)
			goto out;
		if (ph->p_filesz &&
		    ulx_write_user(cr3, start, img + ph->p_offset, ph->p_filesz) < 0)
			goto out;
	}
	*entry = INTERP_BASE + eh->e_entry;
	rc = 0;
out:
	ulx_free_pages(img, npages);
	return rc;
}

/* The program's interpreter, from its PT_INTERP segment: a path in the image. */
static const char *interp_path(const void *image, size_t len,
			       const struct elf64_ehdr *eh)
{
	const uint8_t *img = image;

	for (unsigned i = 0; i < eh->e_phnum; i++) {
		const struct elf64_phdr *ph = (const void *)(img + eh->e_phoff +
						       i * sizeof(*ph));

		if (ph->p_type != PT_INTERP)
			continue;
		if (ph->p_offset > len || ph->p_filesz == 0 ||
		    ph->p_filesz > len - ph->p_offset || ph->p_filesz > 255)
			return NULL;
		if (img[ph->p_offset + ph->p_filesz - 1] != '\0')
			return NULL;
		return (const char *)(img + ph->p_offset);
	}
	return NULL;
}

/* The arguments when exec gives none, as for a program the kernel starts. */
static const char default_strs[] = "program";
static const struct ulx_exec_args default_args = {
	.argc = 1,
	.envc = 0,
	.strs = default_strs,
	.len  = sizeof(default_strs),
};

/* Where the packed strings start: just below the platform string. */
static uint64_t strings_at(const struct ulx_exec_args *a)
{
	return PLATFORM_AT - a->len;
}

/* argc + envc NUL-terminated strings must fill exactly a->len bytes. */
static bool strings_ok(const struct ulx_exec_args *a)
{
	size_t off = 0;

	for (uint64_t i = 0; i < (uint64_t)a->argc + a->envc; i++) {
		while (off < a->len && a->strs[off])
			off++;
		if (off >= a->len)
			return false;
		off++;
	}
	return off == a->len;
}

/* The user address of the string at offset *off, which then moves past it. */
static uint64_t next_string(const struct ulx_exec_args *a, size_t *off)
{
	uint64_t va = strings_at(a) + *off;

	*off += strlen(a->strs + *off) + 1;
	return va;
}

/* Write the start-up block into cr3 and set *sp to argc.  From the bottom
 * up it holds: argc, the argv pointers and NULL, the envp pointers and NULL,
 * and the auxiliary vector.  Above it are the strings, then the platform and
 * random bytes at the top of the stack.  The block is built in kernel pages
 * and copied in one go. */
static int write_start(uint64_t cr3, const struct ulx_exec_args *a,
		       const uint64_t *aux, uint64_t *sp)
{
	uint64_t strs = strings_at(a);
	uint64_t nwords = 1 + (a->argc + 1) + (a->envc + 1) + 2 * AUX_PAIRS;
	uint64_t base = (strs - nwords * 8) & ~15ULL;
	size_t total = (size_t)(USER_STACK_TOP - base);
	size_t npages = (total + LX_PAGE - 1) / LX_PAGE;
	uint8_t *b;
	uint64_t *w;
	size_t off = 0;
	unsigned k = 0;
	int rc;

	if (base < USER_STACK_TOP - USER_STACK_SIZE)
		return -1;
	b = ulx_alloc_pages(npages);
	if (!b)
		return -1;

	/* b is page aligned and the block starts at base, so word k is at b + 8k. */
	w = (uint64_t *)(void *)b;
	memcpy(b + (strs - base), a->strs, a->len);
	memcpy(b + (PLATFORM_AT - base), "x86_64", 7);
	for (unsigned i = 0; i < 16; i++)            /* fixed, not random */
		b[RANDOM_AT - base + i] = (uint8_t)(0xa5 ^ (i * 17));

	w[k++] = a->argc;
	for (uint32_t i = 0; i < a->argc; i++)
		w[k++] = next_string(a, &off);
	w[k++] = 0;
	for (uint32_t i = 0; i < a->envc; i++)
		w[k++] = next_string(a, &off);
	w[k++] = 0;
	for (unsigned i = 0; i < 2 * AUX_PAIRS; i++)
		w[k++] = aux[i];

	rc = ulx_write_user(cr3, base, b, total);
	ulx_free_pages(b, npages);
	*sp = base;
	return rc;
}

int lx_load(uint64_t cr3, const void *image, size_t len,
	    const struct ulx_exec_args *args, uint64_t *entry, uint64_t *sp)
{
	const struct elf64_ehdr *eh = image;
	const struct elf64_phdr *ph;
	const uint8_t *img = image;
	const char *interp;
	uint64_t phdr_va = 0, main_entry, interp_base = 0;
	uint64_t aux[2 * AUX_PAIRS];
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
	main_entry = *entry;

	/* A dynamic program starts in its interpreter, which loads the libraries
	 * and then jumps to the program's entry point (AT_ENTRY). */
	interp = interp_path(image, len, eh);
	if (interp) {
		if (load_interp(cr3, interp, entry) < 0)
			return -1;
		interp_base = INTERP_BASE;
	} else {
		for (unsigned i = 0; i < eh->e_phnum; i++) {
			if (ph[i].p_type == PT_INTERP)
				return -1;     /* an interpreter path that is not usable */
		}
	}

	if (!args)
		args = &default_args;
	if (!strings_ok(args))
		return -1;

#define AUX(t, v) do { aux[n++] = (t); aux[n++] = (uint64_t)(v); } while (0)
	AUX(AT_PHDR,    phdr_va);
	AUX(AT_PHENT,   sizeof(*ph));
	AUX(AT_PHNUM,   eh->e_phnum);
	AUX(AT_PAGESZ,  LX_PAGE);
	AUX(AT_BASE,    interp_base);
	AUX(AT_FLAGS,   0);
	AUX(AT_ENTRY,   main_entry);
	AUX(AT_UID,     0);
	AUX(AT_EUID,    0);
	AUX(AT_GID,     0);
	AUX(AT_EGID,    0);
	AUX(AT_PLATFORM, PLATFORM_AT);
	AUX(AT_HWCAP,   0);
	AUX(AT_CLKTCK,  100);
	AUX(AT_SECURE,  0);
	AUX(AT_RANDOM,  RANDOM_AT);
	AUX(AT_EXECFN,  strings_at(args));
	AUX(AT_NULL,    0);
#undef AUX

	return write_start(cr3, args, aux, sp);
}
