// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * process.c - arch_prctl and uname.  The thread pointer is the process's
 * FS base; the kernel keeps it per process and reloads it on every switch.
 */
#include "linux.h"

#define ARCH_SET_FS 0x1002
#define ARCH_GET_FS 0x1003

#define UTS_FIELD 65                 /* struct utsname: six fields */
#define UTS_LEN   (6 * UTS_FIELD)

long lx_arch_prctl(long code, long addr)
{
	uint64_t fs;

	switch (code) {
	case ARCH_SET_FS:
		if (addr < 0 || ulx_proc_set_fs_base((uint64_t)addr) < 0)
			return -LX_EINVAL;
		return 0;
	case ARCH_GET_FS:
		fs = ulx_proc_fs_base();
		if (ulx_user_copy_out((uint64_t)addr, &fs, sizeof(fs)) < 0)
			return -LX_EFAULT;
		return 0;
	default:
		return -LX_EINVAL;
	}
}

long lx_uname(long uaddr)
{
	static const char *const fields[6] = {
		"Linux", "unlax", "6.0.0-unlax", "#1", "x86_64", "(none)",
	};
	char uts[UTS_LEN];

	memset(uts, 0, sizeof(uts));
	for (unsigned i = 0; i < 6; i++) {
		size_t n = strlen(fields[i]);

		if (n >= UTS_FIELD)
			n = UTS_FIELD - 1;
		memcpy(uts + i * UTS_FIELD, fields[i], n);
	}
	if (ulx_user_copy_out((uint64_t)uaddr, uts, sizeof(uts)) < 0)
		return -LX_EFAULT;
	return 0;
}
