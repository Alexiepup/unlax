// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * block.c - the registry of block devices and the checked path to them.
 *
 * A driver registers a device while its module is loading.  Every request
 * comes through ulx_block_read/write/flush, which check the device is still
 * registered and the range is inside it before the driver's ops run.  The
 * owning module cannot be unloaded while its devices exist.
 */
#include <ulx/kernel.h>
#include <ulx/module.h>
#include "kern.h"

#define BLOCK_MAX 32   /* disks plus their partitions */

struct block_slot {
	struct ulx_block_dev *dev;     /* NULL when the slot is free */
	const void *owner;             /* the module that registered it */
};

static struct block_slot slots[BLOCK_MAX];

static struct block_slot *slot_of(const struct ulx_block_dev *dev)
{
	for (unsigned i = 0; i < BLOCK_MAX; i++) {
		if (slots[i].dev == dev)
			return &slots[i];
	}
	return NULL;
}

static int sector_size_ok(uint32_t s)
{
	return s >= 512 && s <= 4096 && (s & (s - 1)) == 0;
}

/* Enter a device in the registry for `owner`.  Partitions come in here
 * directly; drivers come in through ulx_block_register(). */
int block_insert(struct ulx_block_dev *dev, const void *owner)
{
	struct block_slot *free_slot = NULL;

	if (slot_of(dev))
		return ULX_EBUSY;
	for (unsigned i = 0; i < BLOCK_MAX; i++) {
		if (slots[i].dev) {
			if (strcmp(slots[i].dev->name, dev->name) == 0)
				return ULX_EBUSY;
		} else if (!free_slot) {
			free_slot = &slots[i];
		}
	}
	if (!free_slot)
		return ULX_ENOMEM;

	free_slot->dev = dev;
	free_slot->owner = owner;
	kinfo("block: registered '%s' (%lu sectors of %lu bytes)\n", dev->name,
	      (unsigned long)dev->sectors, (unsigned long)dev->sector_size);
	return 0;
}

const void *block_owner(const struct ulx_block_dev *dev)
{
	struct block_slot *s = slot_of(dev);

	return s ? s->owner : NULL;
}

int ulx_block_register(struct ulx_block_dev *dev)
{
	int rc;

	if (!module_loading_owner())
		return ULX_EPERM;	/* only a module being loaded may register */
	if (!dev || !dev->ops || !dev->ops->read || !dev->ops->write)
		return ULX_EINVAL;
	{
		size_t n = strlen(dev->name);

		if (n == 0 || n >= ULX_BLOCK_NAME_MAX || !sector_size_ok(dev->sector_size) ||
		    dev->sectors == 0)
			return ULX_EINVAL;
	}
	rc = block_insert(dev, module_loading_owner());
	if (rc < 0)
		return rc;
	part_scan(dev);		/* partitions appear as devices named <disk>pN */
	return 0;
}

int ulx_block_unregister(struct ulx_block_dev *dev)
{
	struct block_slot *s = slot_of(dev);

	if (!s)
		return ULX_ENOENT;
	s->dev = NULL;
	s->owner = NULL;
	return 0;
}

struct ulx_block_dev *ulx_block_lookup(const char *name)
{
	if (!name)
		return NULL;
	for (unsigned i = 0; i < BLOCK_MAX; i++) {
		if (slots[i].dev && strcmp(slots[i].dev->name, name) == 0)
			return slots[i].dev;
	}
	return NULL;
}

/* A request must name a registered device and a range inside it. */
static int check_range(const struct ulx_block_dev *dev, uint64_t lba,
		       uint32_t count, const void *buf)
{
	if (!slot_of(dev))
		return ULX_ENOENT;
	if (count == 0 || !buf)
		return ULX_EINVAL;
	if (lba >= dev->sectors || count > dev->sectors - lba)
		return ULX_EINVAL;
	return 0;
}

int ulx_block_read(struct ulx_block_dev *dev, uint64_t lba, uint32_t count, void *buf)
{
	int rc = check_range(dev, lba, count, buf);

	return rc ? rc : dev->ops->read(dev, lba, count, buf);
}

int ulx_block_write(struct ulx_block_dev *dev, uint64_t lba, uint32_t count, const void *buf)
{
	int rc = check_range(dev, lba, count, buf);

	return rc ? rc : dev->ops->write(dev, lba, count, buf);
}

int ulx_block_flush(struct ulx_block_dev *dev)
{
	if (!slot_of(dev))
		return ULX_ENOENT;
	return dev->ops->flush ? dev->ops->flush(dev) : 0;
}

/* ---- for the module loader ---- */

int block_owner_busy(const void *owner)
{
	for (unsigned i = 0; i < BLOCK_MAX; i++) {
		if (slots[i].dev && slots[i].owner == owner)
			return 1;
	}
	return 0;
}

void block_drop_owner(const void *owner)
{
	for (unsigned i = 0; i < BLOCK_MAX; i++) {
		if (slots[i].dev && slots[i].owner == owner) {
			slots[i].dev = NULL;
			slots[i].owner = NULL;
		}
	}
}
