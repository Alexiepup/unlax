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
#define AT_ENTRY     9
#define AT_UID      11
#define AT_EUID     12
#define AT_GID      13
#define AT_EGID     14
#define AT_HWCAP    16
#define AT_CLKTCK   17
#define AT_SECURE   23
#define AT_RANDOM   25

/* Where the start-up data sits on the top stack page. */
#define STK_STRING  3900       /* argv[0] */
#define STK_RANDOM  4080       /* AT_RANDOM bytes: 16 */

int lx_load(uint64_t cr3, const void *image, size_t len,
	    uint64_t *entry, uint64_t *sp)
{
	const struct elf64_ehdr *eh = image;
	const struct elf64_phdr *ph;
	const uint8_t *img = image;
	uint64_t phdr_va = 0, base = USER_STACK_TOP - LX_PAGE;
	uint64_t page[LX_PAGE / 8];
	uint8_t *b = (uint8_t *)page;
	static const char prog[] = "program";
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
	AUX(AT_ENTRY,   *entry);
	AUX(AT_UID,     0);
	AUX(AT_EUID,    0);
	AUX(AT_GID,     0);
	AUX(AT_EGID,    0);
	AUX(AT_HWCAP,   0);
	AUX(AT_CLKTCK,  100);
	AUX(AT_SECURE,  0);
	AUX(AT_RANDOM,  base + STK_RANDOM);
	AUX(AT_NULL,    0);
#undef AUX

	memcpy(b + STK_STRING, prog, sizeof(prog));
	for (unsigned i = 0; i < 16; i++)            /* fixed, not random */
		b[STK_RANDOM + i] = (uint8_t)(0xa5 ^ (i * 17));

	if (ulx_write_user(cr3, base, page, LX_PAGE) < 0)
		return -1;
	*sp = base;                                  /* argc: 16-byte aligned */
	return 0;
}
