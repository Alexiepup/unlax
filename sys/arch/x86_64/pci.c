// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * pci.c - PCI configuration space and device enumeration (x86_64).
 *
 * Configuration space is reached through the legacy mechanism #1: an
 * address written to port 0xCF8 selects a register, and 0xCFC reads or
 * writes it.  Every bus is scanned once at boot.  Each function found is
 * recorded with its class code and its decoded base address registers, so
 * drivers never touch configuration space themselves.
 */
#include <ulx/kernel.h>
#include <ulx/arch.h>
#include <ulx/module.h>
#include "../../kern/kern.h"

#define PCI_CFG_ADDR 0xcf8
#define PCI_CFG_DATA 0xcfc
#define PCI_MAX_DEVS 64

#define PCI_COMMAND     0x04
#define PCI_CMD_MEM     0x0002
#define PCI_CMD_MASTER  0x0004
#define PCI_CMD_INTX_OFF 0x0400
#define PCI_BAR0        0x10

static struct ulx_pci_dev devs[PCI_MAX_DEVS];
static unsigned ndevs;

static uint32_t cfg_addr(unsigned bus, unsigned dev, unsigned fn, unsigned off)
{
	return 0x80000000u | (bus << 16) | ((dev & 31) << 11) |
	       ((fn & 7) << 8) | (off & 0xfc);
}

static uint32_t cfg_read32(unsigned bus, unsigned dev, unsigned fn, unsigned off)
{
	outl(PCI_CFG_ADDR, cfg_addr(bus, dev, fn, off));
	return inl(PCI_CFG_DATA);
}

static uint16_t cfg_read16(unsigned bus, unsigned dev, unsigned fn, unsigned off)
{
	return (uint16_t)(cfg_read32(bus, dev, fn, off) >> ((off & 2) * 8));
}

static void cfg_write32(unsigned bus, unsigned dev, unsigned fn, unsigned off, uint32_t v)
{
	outl(PCI_CFG_ADDR, cfg_addr(bus, dev, fn, off));
	outl(PCI_CFG_DATA, v);
}

/* A 16-bit write leaves the status register alone, so no write-one-to-clear
 * bits are touched by accident. */
static void cfg_write16(unsigned bus, unsigned dev, unsigned fn, unsigned off, uint16_t v)
{
	outl(PCI_CFG_ADDR, cfg_addr(bus, dev, fn, off));
	outw(PCI_CFG_DATA + (off & 2), v);
}

/* Work out the size of each base address register by writing all ones and
 * reading back the bits the device lets change.  Decoding is turned off
 * while this happens, and restored afterwards. */
static void size_bars(struct ulx_pci_dev *d)
{
	unsigned b = d->bus, dv = d->dev, f = d->func;
	uint16_t cmd = cfg_read16(b, dv, f, PCI_COMMAND);

	cfg_write16(b, dv, f, PCI_COMMAND, cmd & ~(PCI_CMD_MEM | 0x1));

	for (unsigned i = 0; i < ULX_PCI_MAX_BARS; i++) {
		unsigned off = PCI_BAR0 + 4 * i;
		uint32_t orig = cfg_read32(b, dv, f, off);

		if (orig & 1) {			/* I/O space */
			uint32_t mask;

			cfg_write32(b, dv, f, off, 0xffffffffu);
			mask = cfg_read32(b, dv, f, off) & ~3u;
			cfg_write32(b, dv, f, off, orig);
			d->bar_io[i] = 1;
			d->bar[i] = orig & ~3u;
			d->bar_size[i] = mask ? (uint32_t)(~mask + 1) : 0;
			continue;
		}
		if (((orig >> 1) & 3) == 2 && i + 1 < ULX_PCI_MAX_BARS) {
			/* 64-bit memory BAR: the high half is the next register. */
			uint32_t hi = cfg_read32(b, dv, f, off + 4);
			uint64_t mask;

			cfg_write32(b, dv, f, off, 0xffffffffu);
			cfg_write32(b, dv, f, off + 4, 0xffffffffu);
			mask = ((uint64_t)cfg_read32(b, dv, f, off + 4) << 32) |
			       (cfg_read32(b, dv, f, off) & ~0xfu);
			cfg_write32(b, dv, f, off, orig);
			cfg_write32(b, dv, f, off + 4, hi);
			d->bar[i] = ((uint64_t)hi << 32) | (orig & ~0xfu);
			d->bar_size[i] = mask ? ~mask + 1 : 0;
			i++;			/* consumed the high half */
			continue;
		}
		{
			uint32_t mask;

			cfg_write32(b, dv, f, off, 0xffffffffu);
			mask = cfg_read32(b, dv, f, off) & ~0xfu;
			cfg_write32(b, dv, f, off, orig);
			d->bar[i] = orig & ~0xfu;
			d->bar_size[i] = mask ? (uint32_t)(~mask + 1) : 0;
		}
	}
	cfg_write16(b, dv, f, PCI_COMMAND, cmd);
}

static void add_function(unsigned bus, unsigned dev, unsigned fn, uint32_t id)
{
	struct ulx_pci_dev *d;
	uint32_t cls, hdr;

	if (ndevs == PCI_MAX_DEVS) {
		kwarn("pci: device table full\n");
		return;
	}
	d = &devs[ndevs++];
	memset(d, 0, sizeof(*d));
	d->bus = bus;
	d->dev = dev;
	d->func = fn;
	d->vendor = id & 0xffff;
	d->device = id >> 16;
	cls = cfg_read32(bus, dev, fn, 0x08);
	d->class_code = cls >> 24;
	d->subclass = (cls >> 16) & 0xff;
	d->prog_if = (cls >> 8) & 0xff;
	d->irq_line = cfg_read32(bus, dev, fn, 0x3c) & 0xff;

	hdr = (cfg_read32(bus, dev, fn, 0x0c) >> 16) & 0x7f;
	if (hdr == 0)			/* only ordinary devices have these BARs */
		size_bars(d);

	kinfo("pci %02x:%02x.%u %04x:%04x class %02x:%02x:%02x\n",
	      bus, dev, fn, d->vendor, d->device,
	      d->class_code, d->subclass, d->prog_if);
}

void pci_init(void)
{
	for (unsigned bus = 0; bus < 256; bus++) {
		for (unsigned dev = 0; dev < 32; dev++) {
			uint32_t id = cfg_read32(bus, dev, 0, 0);
			uint32_t hdr;
			unsigned nfn;

			if ((id & 0xffff) == 0xffff)
				continue;
			hdr = (cfg_read32(bus, dev, 0, 0x0c) >> 16) & 0xff;
			nfn = (hdr & 0x80) ? 8 : 1;
			for (unsigned fn = 0; fn < nfn; fn++) {
				id = cfg_read32(bus, dev, fn, 0);
				if ((id & 0xffff) == 0xffff)
					continue;
				add_function(bus, dev, fn, id);
			}
		}
	}
	kinfo("pci: %u functions\n", ndevs);
}

/* ---- module API ---- */

int ulx_pci_find(uint8_t class_code, uint8_t subclass, uint8_t prog_if,
		 unsigned index, struct ulx_pci_dev *out)
{
	unsigned seen = 0;

	if (!out)
		return ULX_EINVAL;
	for (unsigned i = 0; i < ndevs; i++) {
		const struct ulx_pci_dev *d = &devs[i];

		if (d->class_code != class_code || d->subclass != subclass)
			continue;
		if (prog_if != ULX_PCI_ANY && d->prog_if != prog_if)
			continue;
		if (seen++ == index) {
			*out = *d;
			return 0;
		}
	}
	return ULX_ENOENT;
}

int ulx_pci_enable(const struct ulx_pci_dev *d)
{
	uint16_t cmd;

	if (!d)
		return ULX_EINVAL;
	cmd = cfg_read16(d->bus, d->dev, d->func, PCI_COMMAND);
	cfg_write16(d->bus, d->dev, d->func, PCI_COMMAND,
		    cmd | PCI_CMD_MEM | PCI_CMD_MASTER | PCI_CMD_INTX_OFF);
	return 0;
}

void *ulx_pci_map_bar(const struct ulx_pci_dev *d, unsigned bar)
{
	if (!d || bar >= ULX_PCI_MAX_BARS || d->bar_io[bar] || d->bar_size[bar] == 0)
		return NULL;
	return vm_map_device(d->bar[bar], d->bar_size[bar]);
}
