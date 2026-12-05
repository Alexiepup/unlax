// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * main.c - kernel entry and the boot sequence.
 *
 * The boot order is the design of the kernel in miniature:
 *
 *   1. CPU and memory: GDT, IDT, physical memory, a high-half stack.
 *   2. userspace drivers: every USERDRV entry of the initrd becomes a
 *      process that gets only the I/O ports, IRQ lines and device memory
 *      its boot manifest grants, and registers a service.
 *   3. kernel extensions: BOLT entries (new syscalls) and DRIVER entries
 *      (kernel drivers) are loaded in archive order.
 *   4. init: every PROGRAM entry becomes an ordinary process.
 *   5. the scheduler starts; the system runs until nothing is left.
 *
 * Everything past step 1 is in the archive, not in this file.
 */
#include <ulx/kernel.h>
#include <ulx/abi.h>
#include "kern.h"

#define BOOT_STACK_PAGES 4

/* An initrd name is "base" or "base@grants".  Returns the grant list (or
 * NULL) and copies the base name out. */
static const char *split_name(const char *full, char *base, size_t max)
{
	size_t n = 0;

	while (full[n] && full[n] != '@')
		n++;
	if (n >= max)
		panic("initrd: name too long");
	memcpy(base, full, n);
	base[n] = '\0';
	return full[n] == '@' ? full + n + 1 : NULL;
}

static void spawn(const struct initrd_entry *e, bool driver)
{
	char base[32];
	const char *grants = split_name(e->name, base, sizeof(base));

	if (proc_create(base, e->data, e->size, driver, grants) < 0)
		kwarn("could not start %s\n", base);
}

static void load_module(const struct initrd_entry *e, int kind)
{
	char base[ULX_MODULE_NAME_MAX];

	split_name(e->name, base, sizeof(base));
	module_load(base, e->data, e->size, kind);
}

/* Runs on the high-half boot stack. */
static void boot_main(void)
{
	uint64_t start, end;
	struct initrd_entry e;

	pic_init();
	sse_init();
	ulx_random_init();
	syscall_init();
	pci_init();

	if (boot_find_module(&start, &end) < 0)
		panic("no initrd");
	kinfo("initrd at %p, %lu bytes\n", PHYS_TO_VIRT(start),
	      (unsigned long)(end - start));
	if (initrd_open(start, end) < 0)
		panic("initrd: bad magic");

	/* 2. userspace drivers */
	kinfo("starting userspace drivers\n");
	while (initrd_next(&e)) {
		if (e.kind == INITRD_USERDRV)
			spawn(&e, true);
	}

	/* 3. kernel extensions: bolts and drivers, in archive order */
	kinfo("loading kernel extensions\n");
	initrd_open(start, end);
	while (initrd_next(&e)) {
		if (e.kind == INITRD_BOLT)
			load_module(&e, ULX_BOLT);
		else if (e.kind == INITRD_DRIVER)
			load_module(&e, ULX_DRIVER);
	}

	/* 4. init programs */
	initrd_open(start, end);
	while (initrd_next(&e)) {
		if (e.kind == INITRD_PROGRAM)
			spawn(&e, false);
	}

	/* 5. run */
	pit_init(100);
	pic_unmask(0);
	kinfo("boot complete; starting scheduler\n");
	sched_start();
}

void kmain(uint64_t mbinfo_phys)
{
	uint64_t stack_pa;

	serial_init();
	kinfo("unlax kernel starting\n");

	gdt_init();
	idt_init();

	boot_init(mbinfo_phys);
	pmm_init();
	{
		uint64_t start, end;

		if (boot_find_module(&start, &end) < 0)
			panic("no initrd: pass one as a Multiboot module");
		pmm_reserve(start, end);   /* before anything else is allocated */
	}

	/* The boot stack is in low memory, which later address spaces do
	 * not map.  Move to a stack in the direct map before anything else. */
	stack_pa = pmm_alloc_contig(BOOT_STACK_PAGES);
	if (!stack_pa)
		panic("no memory for the boot stack");
	call_on_stack((uint8_t *)PHYS_TO_VIRT(stack_pa) +
		      BOOT_STACK_PAGES * PAGE_SIZE, boot_main);
}
