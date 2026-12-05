/* SPDX-License-Identifier: GPL-2.0-or-later */
/* multiboot.h - the subset of the Multiboot 1 specification we use. */
#ifndef ULX_MULTIBOOT_H
#define ULX_MULTIBOOT_H

#include <stdint.h>

#define MB_HEADER_MAGIC   0x1BADB002u
#define MB_HEADER_FLAGS   0x00000003u   /* page-align modules, give mem info */
#define MB_BOOTLOADER_MAGIC 0x2BADB002u

#define MB_INFO_MEM       (1u << 0)
#define MB_INFO_MODS      (1u << 3)
#define MB_INFO_MMAP      (1u << 6)

struct mb_info {
	uint32_t flags;
	uint32_t mem_lower;
	uint32_t mem_upper;
	uint32_t boot_device;
	uint32_t cmdline;
	uint32_t mods_count;
	uint32_t mods_addr;
	uint32_t syms[4];
	uint32_t mmap_length;
	uint32_t mmap_addr;
} __attribute__((packed));

struct mb_module {
	uint32_t mod_start;
	uint32_t mod_end;
	uint32_t string;
	uint32_t reserved;
} __attribute__((packed));

struct mb_mmap_entry {
	uint32_t size;         /* size of this entry, excluding this field */
	uint64_t addr;
	uint64_t len;
	uint32_t type;         /* 1 = available RAM */
} __attribute__((packed));

#define MB_MMAP_AVAILABLE 1

#endif /* ULX_MULTIBOOT_H */
