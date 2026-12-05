/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * multiboot.h - the subset of the Multiboot 2 specification we use.
 *
 * Multiboot 2 lets a 64-bit ELF kernel be loaded by GRUB.  The loader
 * enters us in 32-bit protected mode with eax = MB2_BOOTLOADER_MAGIC and
 * ebx = physical address of the boot information structure (a list of
 * tags, each 8-byte aligned).
 */
#ifndef ULX_MULTIBOOT_H
#define ULX_MULTIBOOT_H

#include <stdint.h>

#define MB2_HEADER_MAGIC      0xe85250d6u
#define MB2_ARCH_I386         0u
#define MB2_BOOTLOADER_MAGIC  0x36d76289u

#define MB2_TAG_END           0
#define MB2_TAG_MODULE        3
#define MB2_TAG_MMAP          6

#define MB2_MMAP_AVAILABLE    1

struct mb2_info {
	uint32_t total_size;
	uint32_t reserved;
	/* tags follow */
} __attribute__((packed));

struct mb2_tag {
	uint32_t type;
	uint32_t size;          /* includes this header */
} __attribute__((packed));

struct mb2_tag_module {
	uint32_t type;
	uint32_t size;
	uint32_t mod_start;
	uint32_t mod_end;
	/* cmdline follows, NUL-terminated */
} __attribute__((packed));

struct mb2_tag_mmap {
	uint32_t type;
	uint32_t size;
	uint32_t entry_size;
	uint32_t entry_version;
	/* entries follow */
} __attribute__((packed));

struct mb2_mmap_entry {
	uint64_t base_addr;
	uint64_t length;
	uint32_t type;
	uint32_t reserved;
} __attribute__((packed));

#endif /* ULX_MULTIBOOT_H */
