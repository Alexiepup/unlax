// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * part.c - partition tables: GPT and MBR.
 *
 * A disk is scanned when its driver registers it.  A valid GPT header at
 * LBA 1 wins; if the primary header is damaged, the backup at the last
 * sector is tried.  Without a GPT, the MBR at LBA 0 is read, including
 * extended partitions and the logical partitions in their chain of EBRs
 * (numbered from 5).  A protective MBR entry (type 0xEE) on its own yields
 * no partitions.
 *
 * Each partition becomes a block device named <disk>p<number>.  It takes
 * the disk's owner, forwards every request with an offset added, and so
 * is subject to the same checks as the disk.
 */
#include <ulx/kernel.h>
#include <ulx/abi.h>
#include <ulx/module.h>
#include "kern.h"

#define PART_MAX        32
#define PART_SECTOR_MAX 4096
#define GPT_MAX_ENTRIES 256

struct part {
	struct ulx_block_dev dev;
	struct ulx_block_dev *disk;
	uint64_t start;            /* first sector on the disk */
	int used;
};

static struct part parts[PART_MAX];

/* Scratch sectors.  Each is used for one purpose at a time. */
static uint8_t sec[PART_SECTOR_MAX];   /* reads inside read_bytes() */
static uint8_t hdr[PART_SECTOR_MAX];   /* the GPT header being checked */
static uint8_t mbr[PART_SECTOR_MAX];   /* LBA 0 */
static uint8_t ebr[PART_SECTOR_MAX];   /* an extended boot record */

static uint32_t le32p(const uint8_t *p)
{
	return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t le64p(const uint8_t *p)
{
	return le32p(p) | ((uint64_t)le32p(p + 4) << 32);
}

/* Standard CRC-32 (the one GPT uses), streamed: start with ~0, finish with ~. */
static uint32_t crc32_update(uint32_t crc, const uint8_t *p, size_t n)
{
	while (n--) {
		crc ^= *p++;
		for (int k = 0; k < 8; k++)
			crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1)));
	}
	return crc;
}

/* Copy n bytes starting at byte `off` of the table that begins at base_lba. */
static int read_bytes(struct ulx_block_dev *d, uint64_t base_lba, uint64_t off,
		      void *dst, size_t n)
{
	uint32_t ss = d->sector_size;
	uint8_t *out = dst;

	while (n) {
		uint64_t lba = base_lba + off / ss;
		size_t in = off % ss;
		size_t take = ss - in < n ? ss - in : n;

		if (ulx_block_read(d, lba, 1, sec) < 0)
			return -1;
		memcpy(out, sec + in, take);
		out += take;
		off += take;
		n -= take;
	}
	return 0;
}

/* ---- partition devices ---- */

static int part_read(struct ulx_block_dev *dev, uint64_t lba, uint32_t count, void *buf)
{
	struct part *p = dev->priv;

	return ulx_block_read(p->disk, p->start + lba, count, buf);
}

static int part_write(struct ulx_block_dev *dev, uint64_t lba, uint32_t count, const void *buf)
{
	struct part *p = dev->priv;

	return ulx_block_write(p->disk, p->start + lba, count, buf);
}

static int part_flush(struct ulx_block_dev *dev)
{
	struct part *p = dev->priv;

	return ulx_block_flush(p->disk);
}

static const struct ulx_block_ops part_ops = {
	.read = part_read,
	.write = part_write,
	.flush = part_flush,
};

static void put_decimal(char *dst, unsigned v)
{
	char tmp[8];
	unsigned n = 0;

	do {
		tmp[n++] = '0' + v % 10;
		v /= 10;
	} while (v);
	while (n)
		*dst++ = tmp[--n];
	*dst = '\0';
}

/* Register partition `number` of disk.  kind is "GPT" or "MBR". */
static void add_part(struct ulx_block_dev *disk, unsigned number, uint64_t start,
		     uint64_t count, const char *kind, const char *label)
{
	char name[ULX_BLOCK_NAME_MAX];
	size_t n = strlen(disk->name);
	struct part *p = NULL;

	if (n + 1 + 3 >= ULX_BLOCK_NAME_MAX) {
		kwarn("part: %s: name too long for partition %u\n", disk->name, number);
		return;
	}
	memcpy(name, disk->name, n);
	name[n] = 'p';
	put_decimal(name + n + 1, number);

	for (unsigned i = 0; i < PART_MAX; i++) {
		if (!parts[i].used) {
			p = &parts[i];
			break;
		}
	}
	if (!p) {
		kwarn("part: no room for %s\n", name);
		return;
	}

	memset(p, 0, sizeof(*p));
	memcpy(p->dev.name, name, sizeof(name));
	p->dev.sector_size = disk->sector_size;
	p->dev.sectors = count;
	p->dev.ops = &part_ops;
	p->dev.priv = p;
	p->disk = disk;
	p->start = start;
	if (block_insert(&p->dev, block_owner(disk)) < 0) {
		kwarn("part: could not register %s\n", name);
		return;
	}
	p->used = 1;
	kinfo("part: %s (%s) starts at sector %lu, %lu sectors%s%s\n", name, kind,
	      (unsigned long)start, (unsigned long)count,
	      label[0] ? ", " : "", label);
}

/* ---- GPT ---- */

/* GPT stores names as UTF-16LE.  Keep the ASCII part; anything else is '?'. */
static void utf16_label(const uint8_t *src, size_t units, char *dst)
{
	size_t n = 0;

	for (size_t u = 0; u < units; u++) {
		unsigned c = src[2 * u] | (src[2 * u + 1] << 8);

		if (c == 0)
			break;
		dst[n++] = (c >= 0x20 && c < 0x7f) ? (char)c : '?';
	}
	dst[n] = '\0';
}

/* Try the GPT header at hdr_lba.  Returns 1 if a valid table was added. */
static int gpt_try(struct ulx_block_dev *disk, uint64_t hdr_lba)
{
	uint32_t ss = disk->sector_size;
	uint32_t hsize, nentries, esize, want_hcrc, want_ecrc;
	uint64_t first_usable, last_usable, entries_lba, nbytes, nsec;
	uint32_t crc;

	if (ulx_block_read(disk, hdr_lba, 1, hdr) < 0)
		return 0;
	if (memcmp(hdr, "EFI PART", 8) != 0)
		return 0;

	hsize = le32p(hdr + 12);
	want_hcrc = le32p(hdr + 16);
	if (hsize < 92 || hsize > ss)
		return 0;
	/* The header CRC is taken with its own field zeroed. */
	crc = crc32_update(0xffffffffu, hdr, 16);
	crc = crc32_update(crc, (const uint8_t *)"\0\0\0\0", 4);
	crc = crc32_update(crc, hdr + 20, hsize - 20);
	if (~crc != want_hcrc) {
		kwarn("part: %s: GPT header at %lu fails its checksum\n",
		      disk->name, (unsigned long)hdr_lba);
		return 0;
	}
	if (le64p(hdr + 24) != hdr_lba)
		return 0;

	first_usable = le64p(hdr + 40);
	last_usable = le64p(hdr + 48);
	entries_lba = le64p(hdr + 72);
	nentries = le32p(hdr + 80);
	esize = le32p(hdr + 84);
	want_ecrc = le32p(hdr + 88);

	if (esize < 128 || esize > ss || (esize % 8) != 0)
		return 0;
	if (nentries == 0 || nentries > GPT_MAX_ENTRIES)
		return 0;
	if (first_usable > last_usable || last_usable >= disk->sectors)
		return 0;
	nbytes = (uint64_t)nentries * esize;
	nsec = (nbytes + ss - 1) / ss;
	if (entries_lba < 1 || entries_lba + nsec > disk->sectors)
		return 0;

	/* The entries array has its own CRC, over all of its bytes. */
	crc = 0xffffffffu;
	for (uint64_t s = 0; s < nsec; s++) {
		size_t len = ss;

		if (s == nsec - 1 && nbytes % ss)
			len = nbytes % ss;
		if (ulx_block_read(disk, entries_lba + s, 1, sec) < 0)
			return 0;
		crc = crc32_update(crc, sec, len);
	}
	if (~crc != want_ecrc) {
		kwarn("part: %s: GPT entries fail their checksum\n", disk->name);
		return 0;
	}

	for (uint32_t i = 0; i < nentries; i++) {
		uint8_t e[128];
		uint64_t first, last;
		char label[37];
		int used = 0;

		if (read_bytes(disk, entries_lba, (uint64_t)i * esize, e, sizeof(e)) < 0)
			return 0;
		for (int k = 0; k < 16; k++)
			used |= e[k];			/* type GUID all zero: empty slot */
		if (!used)
			continue;
		first = le64p(e + 32);
		last = le64p(e + 40);
		if (first < first_usable || last > last_usable || first > last) {
			kwarn("part: %s: partition %u lies outside the usable area\n",
			      disk->name, i + 1);
			continue;
		}
		utf16_label(e + 56, 36, label);
		add_part(disk, i + 1, first, last - first + 1, "GPT", label);
	}
	return 1;
}

/* ---- MBR, extended and logical partitions ---- */

static int is_extended(uint8_t type)
{
	return type == 0x05 || type == 0x0f || type == 0x85;
}

/* Walk the chain of EBRs inside an extended partition. */
static void walk_logical(struct ulx_block_dev *disk, uint64_t ext_base, uint64_t ext_count)
{
	uint64_t ebr_lba = ext_base;
	unsigned number = 5;

	for (unsigned hop = 0; hop < 64; hop++) {
		const uint8_t *e0, *e1;
		uint64_t abs, rel_next;

		if (ulx_block_read(disk, ebr_lba, 1, ebr) < 0)
			return;
		if (ebr[510] != 0x55 || ebr[511] != 0xaa)
			return;

		e0 = ebr + 0x1be;
		e1 = e0 + 16;
		if (e0[4] && !is_extended(e0[4]) && le32p(e0 + 12)) {
			abs = ebr_lba + le32p(e0 + 8);
			if (le32p(e0 + 8) && abs + le32p(e0 + 12) <= disk->sectors)
				add_part(disk, number++, abs, le32p(e0 + 12), "MBR", "logical");
		}

		/* Entry 2 points at the next EBR, relative to the extended partition. */
		if (!is_extended(e1[4]) || le32p(e1 + 8) == 0)
			return;
		rel_next = le32p(e1 + 8);
		if (rel_next >= ext_count)
			return;
		ebr_lba = ext_base + rel_next;
	}
}

static int mbr_scan(struct ulx_block_dev *disk)
{
	if (ulx_block_read(disk, 0, 1, mbr) < 0)
		return 0;
	if (mbr[510] != 0x55 || mbr[511] != 0xaa)
		return 0;

	for (unsigned i = 0; i < 4; i++) {
		const uint8_t *e = mbr + 0x1be + 16 * i;
		uint8_t type = e[4];
		uint64_t start = le32p(e + 8), count = le32p(e + 12);

		if (type == 0 || type == 0xee)	/* empty, or protective MBR */
			continue;
		if (is_extended(type)) {
			walk_logical(disk, start, count);
			continue;
		}
		if (start == 0 || count == 0 || start + count > disk->sectors) {
			kwarn("part: %s: primary entry %u is outside the disk\n", disk->name, i + 1);
			continue;
		}
		add_part(disk, i + 1, start, count, "MBR", "");
	}
	return 1;
}

/* ---- entry point, called when a disk is registered ---- */

void part_scan(struct ulx_block_dev *disk)
{
	if (disk->sector_size > PART_SECTOR_MAX)
		return;

	if (ulx_block_read(disk, 1, 1, hdr) == 0 && memcmp(hdr, "EFI PART", 8) == 0) {
		if (gpt_try(disk, 1) || gpt_try(disk, disk->sectors - 1))
			return;
		kwarn("part: %s: GPT is damaged and no valid backup exists\n", disk->name);
	}
	if (!mbr_scan(disk))
		kinfo("part: %s: no partition table\n", disk->name);
}
