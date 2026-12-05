/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * crc32c.h - CRC32C checksum (Castagnoli, reflected, init and final xor ~0).
 */
#ifndef LAXFS_CRC32C_H
#define LAXFS_CRC32C_H

#include <stddef.h>
#include <stdint.h>

/* CRC of one buffer. */
uint32_t laxfs_crc32c(const void *data, size_t len);

/*
 * Continue a CRC over more data.  Start with 0xffffffff and finish by
 * xor-ing with 0xffffffff, or use laxfs_crc32c() for a single buffer.
 */
uint32_t laxfs_crc32c_update(uint32_t crc, const void *data, size_t len);

#endif
