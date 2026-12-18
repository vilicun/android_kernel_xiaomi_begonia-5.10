/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The vendor drivers here were written for 4.14. This header is force-included
 * for the whole drivers/misc/mediatek tree and restores the plain renames that
 * 5.10 made, so that only real behaviour changes need editing in the drivers.
 */
#ifndef MTK_VENDOR_COMPAT_H
#define MTK_VENDOR_COMPAT_H
#ifndef __ASSEMBLY__

#include <linux/io.h>
#include <linux/ktime.h>
#include <linux/timekeeping.h>
#include <linux/rtc.h>
#include <linux/pm_wakeup.h>
#include <linux/proc_fs.h>
#include <linux/of.h>
#include <linux/slab.h>
#include <linux/regulator/driver.h>
#include <asm/arch_timer.h>
#include <linux/sched/clock.h>

/* the vendor helper returned sched_clock() and the raw counter behind it */
static inline u64 sched_clock_get_cyc(u64 *cyc)
{
	*cyc = __arch_counter_get_cntvct();
	return sched_clock();
}

#ifndef __asmeq
#define __asmeq(x, y)	".ifnc " x "," y " ; .err ; .endif\n\t"
#endif
#include <linux/uaccess.h>
#include <linux/sched.h>
#include <linux/sched/types.h>
#include <uapi/linux/sched/types.h>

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

static inline s64 timeval_to_ns(const struct timeval *tv)
{
	return (s64)tv->tv_sec * NSEC_PER_SEC + tv->tv_usec * NSEC_PER_USEC;
}

#define regulator_linear_range		linear_range
#define arch_counter_get_cntvct()	__arch_counter_get_cntvct()
#define ktime_get_boot_ns()		ktime_get_boottime_ns()
#define timespec			timespec64
#define getnstimeofday(ts)		ktime_get_real_ts64(ts)
#define get_monotonic_boottime(ts)	ktime_get_boottime_ts64(ts)
#define getrawmonotonic(ts)		ktime_get_raw_ts64(ts)
#define ktime_get_ts(ts)		ktime_get_ts64(ts)
#define timespec_to_ns(ts)		timespec64_to_ns(ts)
#define ns_to_timespec(ns)		ns_to_timespec64(ns)

#define rtc_time_to_tm(t, tm)		rtc_time64_to_tm(t, tm)
static inline int rtc_tm_to_time(struct rtc_time *tm, unsigned long *time)
{
	*time = rtc_tm_to_time64(tm);
	return 0;
}

#define ioremap_nocache(addr, size)	ioremap(addr, size)

static inline void wakeup_source_init(struct wakeup_source *ws, const char *name)
{
	memset(ws, 0, sizeof(*ws));
	ws->name = name;
	wakeup_source_add(ws);
}

static inline void wakeup_source_trash(struct wakeup_source *ws)
{
	wakeup_source_remove(ws);
}

#include <linux/timer.h>
void mtk_setup_timer(struct timer_list *t, void (*fn)(unsigned long), unsigned long data);
#define setup_timer(t, fn, data) \
	mtk_setup_timer(t, (void (*)(unsigned long))(fn), (unsigned long)(data))

#define get_ds()			KERNEL_DS
#define dma_zalloc_coherent(d, s, h, g)	dma_alloc_coherent(d, s, h, g)
#define ktime_to_timespec(kt)		ktime_to_timespec64(kt)

#include <linux/pinctrl/consumer.h>
#include <linux/compat.h>
#define compat_timeval			old_timeval32
#define compat_timespec			old_timespec32
#define timespec_sub(a, b)		timespec64_sub(a, b)
#define time_to_tm(t, off, tm)		time64_to_tm(t, off, tm)
#define mktime(y, mo, d, h, mi, se)	mktime64(y, mo, d, h, mi, se)
#define rtc_device_register(name, dev, ops, owner) \
	devm_rtc_device_register(dev, name, ops, owner)

/* 4.14 arm64 cluster helpers, rebuilt on the 5.10 topology (mtk_vendor_compat.c) */
#include <linux/cpumask.h>
int arch_get_nr_clusters(void);
int arch_get_cluster_id(unsigned int cpu);
void arch_get_cluster_cpus(struct cpumask *cpus, int cluster_id);

void mtk_setup_deferrable_timer(struct timer_list *t, void (*fn)(unsigned long),
				unsigned long data);
#define setup_deferrable_timer(t, fn, data) \
	mtk_setup_deferrable_timer(t, (void (*)(unsigned long))(fn), (unsigned long)(data))

#define SEND_SIG_FORCED			SEND_SIG_PRIV
static inline struct timespec64 mtk_monotonic_coarse(void)
{
	struct timespec64 ts;

	ktime_get_coarse_ts64(&ts);
	return ts;
}
#define get_monotonic_coarse()		mtk_monotonic_coarse()
/* arm64 5.10 has no separate FIQ masking */
#define local_fiq_disable()		do { } while (0)
#define local_fiq_enable()		do { } while (0)

/* 5.10 renamed the mm lock */
#define mmap_sem			mmap_lock
#ifndef ACCESS_ONCE
#define ACCESS_ONCE(x)			(*(volatile typeof(x) *)&(x))
#endif
#define probe_kernel_address(addr, val)	get_kernel_nofault(val, addr)

/* arm64 cache maintenance: (start, size) became (start, end) */
#include <asm/cacheflush.h>
#include <linux/dma-direction.h>
#define __inval_dcache_area(p, n) \
	dcache_inval_poc((unsigned long)(p), (unsigned long)(p) + (n))

/* the numbered pm_qos classes of 4.14 are in <linux/pm_qos_mtk.h> */
#include <linux/pm_qos.h>

/* drivers outside drivers/misc/mediatek lean on headers 4.14 pulled in indirectly */
#include <linux/of_platform.h>
#include <linux/iio/consumer.h>
#include <linux/suspend.h>

#define timespec_add(a, b)		timespec64_add(a, b)
#define timespec_compare(a, b)		timespec64_compare(a, b)

/* access_ok() lost its VERIFY_READ/WRITE argument */
static inline int mtk_access_ok(const void __user *p, unsigned long n)
{
	return access_ok(p, n);
}
#undef access_ok
#define VERIFY_READ	0
#define VERIFY_WRITE	1
#define MTK_AOK3(type, p, n)	mtk_access_ok((const void __user *)(p), n)
#define MTK_AOK2(p, n)		mtk_access_ok((const void __user *)(p), n)
#define MTK_AOK_PICK(_1, _2, _3, name, ...)	name
#define access_ok(...)	MTK_AOK_PICK(__VA_ARGS__, MTK_AOK3, MTK_AOK2)(__VA_ARGS__)

/* 4.14 MediaTek added these to asm/setup.h */
struct mem_desc {
	u64 start;
	u64 size;
};
struct dram_info {
	u32 rank_num;
	struct mem_desc rank_info[4];
};

/* energy model and isolation types that only the 4.14 scheduler had */
struct idle_state {
	unsigned long power;
};
#define cpu_isolated(cpu)		0

/* other 4.14 MediaTek scheduler calls (drivers/misc/mediatek/sched) */
#include <linux/sched/mtk_vendor.h>

#endif /* __ASSEMBLY__ */
#endif
