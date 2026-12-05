// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * cmos.c - a kernel driver: reads the real-time clock at boot.
 *
 * The CMOS RTC sits behind an index port (0x70) and a data port (0x71).
 * This is an ordinary kernel driver: it runs in ring 0 and does its work
 * at load time, then logs the wall-clock time it found.
 */
#include <ulx/kernel.h>
#include <ulx/arch.h>
#include <ulx/module.h>

#define CMOS_INDEX 0x70
#define CMOS_DATA  0x71
#define RTC_SEC    0x00
#define RTC_MIN    0x02
#define RTC_HOUR   0x04
#define RTC_DAY    0x07
#define RTC_MON    0x08
#define RTC_YEAR   0x09
#define RTC_STATB  0x0b

static uint8_t cmos_read(uint8_t reg)
{
	outb(CMOS_INDEX, reg);
	io_wait();
	return inb(CMOS_DATA);
}

static unsigned bcd(uint8_t v, int is_bcd)
{
	return is_bcd ? (v >> 4) * 10 + (v & 0x0f) : v;
}

static int cmos_init(void)
{
	uint8_t statb = cmos_read(RTC_STATB);
	int is_bcd = !(statb & 0x04);

	kinfo("rtc: %04u-%02u-%02u %02u:%02u:%02u (RTC time)\n",
	      2000 + bcd(cmos_read(RTC_YEAR), is_bcd),
	      bcd(cmos_read(RTC_MON), is_bcd),
	      bcd(cmos_read(RTC_DAY), is_bcd),
	      bcd(cmos_read(RTC_HOUR), is_bcd),
	      bcd(cmos_read(RTC_MIN), is_bcd),
	      bcd(cmos_read(RTC_SEC), is_bcd));
	return 0;
}

ULX_MODULE(ULX_DRIVER, "cmos-rtc", cmos_init, NULL);
