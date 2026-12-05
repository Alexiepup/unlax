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

/* Where the start-up data sits on the top stack page. */
#define STK_STRING   3900      /* argv[0], and AT_EXECFN */
#define STK_PLATFORM 3880      /* AT_PLATFORM: "x86_64" */
#define STK_RANDOM   4080      /* AT_RANDOM bytes: 16 */

/* Read a whole file from the volume into kernel pages. */
static int read_volume_file(const char *path, uint8_t **out, size_t *len)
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

	if (read_volume_file(path, &img, &len) != 0)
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

int lx_load(uint64_t cr3, const void *image, size_t len,
	    uint64_t *entry, uint64_t *sp)
{
	const struct elf64_ehdr *eh = image;
	const struct elf64_phdr *ph;
	const uint8_t *img = image;
	uint64_t phdr_va = 0, base = USER_STACK_TOP - LX_PAGE;
	uint64_t page[LX_PAGE / 8];
	uint8_t *b = (uint8_t *)page;
	const char *interp;
	uint64_t main_entry, interp_base = 0;
	static const char prog[] = "program";
	static const char platform[] = "x86_64";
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
	AUX(AT_BASE,    interp_base);
	AUX(AT_FLAGS,   0);
	AUX(AT_ENTRY,   main_entry);
	AUX(AT_UID,     0);
	AUX(AT_EUID,    0);
	AUX(AT_GID,     0);
	AUX(AT_EGID,    0);
	AUX(AT_PLATFORM, base + STK_PLATFORM);
	AUX(AT_HWCAP,   0);
	AUX(AT_CLKTCK,  100);
	AUX(AT_SECURE,  0);
	AUX(AT_RANDOM,  base + STK_RANDOM);
	AUX(AT_EXECFN,  base + STK_STRING);
	AUX(AT_NULL,    0);
#undef AUX

	memcpy(b + STK_STRING, prog, sizeof(prog));
	memcpy(b + STK_PLATFORM, platform, sizeof(platform));
	for (unsigned i = 0; i < 16; i++)            /* fixed, not random */
		b[STK_RANDOM + i] = (uint8_t)(0xa5 ^ (i * 17));

	if (ulx_write_user(cr3, base, page, LX_PAGE) < 0)
		return -1;
	*sp = base;                                  /* argc: 16-byte aligned */
	return 0;
}
