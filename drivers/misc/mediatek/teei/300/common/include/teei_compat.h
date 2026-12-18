/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Linux 5.10 removed struct timeval and do_gettimeofday(). The TEE driver still
 * uses both; keep them here, built on ktime_get_real_ts64().
 */
#ifndef TEEI_COMPAT_H
#define TEEI_COMPAT_H

#include <linux/ktime.h>
#include <linux/timekeeping.h>
#include <linux/sched/types.h>
#include <uapi/linux/sched/types.h>	/* struct sched_param lives here in 5.10 */

#ifndef TEEI_HAVE_TIMEVAL
#define TEEI_HAVE_TIMEVAL
struct timeval {
	long tv_sec;
	long tv_usec;
};

static inline void do_gettimeofday(struct timeval *tv)
{
	struct timespec64 ts;

	ktime_get_real_ts64(&ts);
	tv->tv_sec = ts.tv_sec;
	tv->tv_usec = ts.tv_nsec / 1000;
}
#endif

#ifdef CONFIG_ARM64
#include <asm/cacheflush.h>
/* __flush_dcache_area(addr, len) became dcache_clean_inval_poc(start, end) */
#ifndef __flush_dcache_area
#define __flush_dcache_area(addr, len) \
	dcache_clean_inval_poc((unsigned long)(addr), (unsigned long)(addr) + (len))
#endif
#endif

#endif /* TEEI_COMPAT_H */
