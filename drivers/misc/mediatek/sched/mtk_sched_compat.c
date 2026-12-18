// SPDX-License-Identifier: GPL-2.0
/*
 * The parts of the MediaTek 4.14 scheduler that the vendor drivers call, on top
 * of the 5.10 scheduler. kernel/sched/sched.h is force-included (Makefile).
 *
 * Accounting is attached through tracepoints and Android vendor hooks, so the
 * core scheduler only carries the few knobs that cannot be done from outside.
 */
#include <linux/cpu.h>
#include <linux/slab.h>
#include <linux/workqueue.h>
#include <linux/sched/mtk_vendor.h>
#include <trace/events/sched.h>
#include <trace/hooks/sched.h>
#include <uapi/linux/sched/types.h>
#include <mtk_upower.h>

#include <trace/events/mtk_sched.h>
#include <mt-plat/eas_ctrl.h>
#include "rq_stats.h"

/* ---- cluster ("HMP domain") helpers; cluster 0 is the little one ---- */

unsigned int hmp_cpu_is_slowest(int cpu)
{
	return arch_get_cluster_id(cpu) == 0;
}

unsigned int hmp_cpu_is_fastest(int cpu)
{
	return arch_get_cluster_id(cpu) == arch_get_nr_clusters() - 1;
}

bool is_intra_domain(int prev, int target)
{
	return arch_get_cluster_id(prev) == arch_get_cluster_id(target);
}

unsigned long arch_get_max_cpu_capacity(int cpu)
{
	return arch_scale_cpu_capacity(cpu);
}
EXPORT_SYMBOL(arch_get_max_cpu_capacity);

int arch_is_smp(void)
{
	int cpu;

	for_each_possible_cpu(cpu)
		if (arch_scale_cpu_capacity(cpu) !=
		    arch_scale_cpu_capacity(cpumask_first(cpu_possible_mask)))
			return 0;
	return 1;
}
EXPORT_SYMBOL(arch_is_smp);

int arch_is_multi_cluster(void)
{
	return arch_get_nr_clusters() > 1;
}
EXPORT_SYMBOL(arch_is_multi_cluster);

/* ---- utilisation ---- */

unsigned long get_cpu_util(int cpu)
{
	return min(cpu_util_cfs(cpu_rq(cpu)), capacity_orig_of(cpu));
}

unsigned long topology_cur_cpu_capacity(int cpu)
{
	return (arch_scale_cpu_capacity(cpu) *
		arch_scale_freq_capacity(cpu)) >> SCHED_CAPACITY_SHIFT;
}

unsigned long capacity_curr_of(int cpu)
{
	return topology_cur_cpu_capacity(cpu);
}

unsigned long boosted_cpu_util(int cpu, unsigned long other_util)
{
	struct rq *rq = cpu_rq(cpu);

	return uclamp_rq_util_with(rq, cpu_util_cfs(rq) + other_util, NULL);
}

void get_task_util(struct task_struct *p, unsigned long *util,
		   unsigned long *boost_util)
{
	*util = READ_ONCE(p->se.avg.util_avg);
#ifdef CONFIG_UCLAMP_TASK
	*boost_util = clamp_t(unsigned long, *util,
			      uclamp_eff_value(p, UCLAMP_MIN),
			      uclamp_eff_value(p, UCLAMP_MAX));
#else
	*boost_util = *util;
#endif
}

/* ---- capacity margin (headroom used for placement and schedutil) ---- */

#define MTK_DEFAULT_MARGIN	1280

void set_capacity_margin(unsigned int margin)
{
	WRITE_ONCE(mtk_capacity_margin, margin);
}
EXPORT_SYMBOL(set_capacity_margin);

unsigned int get_capacity_margin(void)
{
	return READ_ONCE(mtk_capacity_margin);
}
EXPORT_SYMBOL(get_capacity_margin);

static void probe_map_util_freq(void *data, unsigned long util,
				unsigned long freq, unsigned long cap,
				unsigned long *next_freq,
				struct cpufreq_policy *policy,
				bool *need_freq_update)
{
	unsigned int margin = READ_ONCE(mtk_capacity_margin);

	/* leave the stock formula (util * 1.25) alone unless FPSGO changed it */
	if (margin != MTK_DEFAULT_MARGIN && cap)
		*next_freq = div64_u64((u64)freq * util * margin,
				       (u64)cap * 1024);
}

/* ---- per-task and per-cgroup boost (schedtune replacement) ---- */

int set_task_util_min_pct(pid_t pid, unsigned int pct)
{
	struct sched_attr attr = {
		.size = sizeof(attr),
		.sched_flags = SCHED_FLAG_KEEP_ALL | SCHED_FLAG_UTIL_CLAMP_MIN,
	};
	struct task_struct *p;
	int ret;

	if (pid <= 0)
		return -EINVAL;
	if (pct > 100)
		return -ERANGE;

	attr.sched_util_min = pct * SCHED_CAPACITY_SCALE / 100;

	rcu_read_lock();
	p = find_task_by_vpid(pid);
	if (p)
		get_task_struct(p);
	rcu_read_unlock();
	if (!p)
		return -ESRCH;

	ret = sched_setattr_nocheck(p, &attr);
	put_task_struct(p);
	return ret;
}
EXPORT_SYMBOL(set_task_util_min_pct);

int uclamp_min_pct_for_perf_idx(int idx, int pct)
{
	if (pct < 0 || pct > 100)
		return -ERANGE;

	return mtk_tg_set(idx, MTK_TG_UCLAMP_MIN,
			  pct * SCHED_CAPACITY_SCALE / 100);
}
EXPORT_SYMBOL(uclamp_min_pct_for_perf_idx);

int boost_write_for_perf_idx(int idx, int boost_value)
{
	return mtk_tg_set(idx, MTK_TG_BOOST, clamp(boost_value, 0, 100));
}
EXPORT_SYMBOL(boost_write_for_perf_idx);

int prefer_idle_for_perf_idx(int idx, int prefer_idle)
{
	return mtk_tg_set(idx, MTK_TG_PREFER_IDLE, !!prefer_idle);
}
EXPORT_SYMBOL(prefer_idle_for_perf_idx);

int group_boost_read(int idx)
{
	return mtk_tg_get(idx, MTK_TG_BOOST);
}
EXPORT_SYMBOL(group_boost_read);

int group_prefer_idle_read(int idx)
{
	return mtk_tg_get(idx, MTK_TG_PREFER_IDLE);
}
EXPORT_SYMBOL(group_prefer_idle_read);

int schedtune_task_boost(struct task_struct *p)
{
	return mtk_task_boost(p);
}

int set_stune_task_threshold(int threshold)
{
	if (threshold > 1024 || threshold < -1)
		return -EINVAL;

	/* -1 restores the default: every task is boosted */
	WRITE_ONCE(stune_task_threshold, threshold < 0 ? 0 : threshold);
	return 0;
}

/* ---- core isolation, done with Android's CPU pause ---- */

static DEFINE_MUTEX(mtk_iso_mutex);
static int mtk_iso_vote[NR_CPUS];
static struct cpumask mtk_iso_mask;

void mtk_cpu_isolated_mask(struct cpumask *mask)
{
	cpumask_copy(mask, &mtk_iso_mask);
}

int sched_isolate_cpu(int cpu)
{
	cpumask_t mask;
	int ret = 0;

	if (cpu < 0 || cpu >= nr_cpu_ids || !cpu_online(cpu))
		return -EINVAL;

	mutex_lock(&mtk_iso_mutex);
	if (!mtk_iso_vote[cpu]) {
		/* never pause a CPU someone else has already paused */
		if (!cpu_active(cpu)) {
			ret = -EBUSY;
			goto out;
		}
		cpumask_clear(&mask);
		cpumask_set_cpu(cpu, &mask);
		ret = pause_cpus(&mask);
		if (ret)
			goto out;
		cpumask_set_cpu(cpu, &mtk_iso_mask);
	}
	mtk_iso_vote[cpu]++;
out:
	mutex_unlock(&mtk_iso_mutex);
	return ret;
}
EXPORT_SYMBOL(sched_isolate_cpu);

int sched_deisolate_cpu(int cpu)
{
	cpumask_t mask;
	int ret = 0;

	if (cpu < 0 || cpu >= nr_cpu_ids)
		return -EINVAL;

	mutex_lock(&mtk_iso_mutex);
	if (!mtk_iso_vote[cpu]) {
		ret = -EINVAL;
	} else if (!--mtk_iso_vote[cpu]) {
		cpumask_clear(&mask);
		cpumask_set_cpu(cpu, &mask);
		ret = resume_cpus(&mask);
		if (ret)
			mtk_iso_vote[cpu] = 1;
		else
			cpumask_clear_cpu(cpu, &mtk_iso_mask);
	}
	mutex_unlock(&mtk_iso_mutex);
	return ret;
}
EXPORT_SYMBOL(sched_deisolate_cpu);

/* ---- energy model: only the capacity of each OPP is used ---- */

static struct sched_group_energy mtk_sge[NR_CPUS];
static DEFINE_MUTEX(mtk_sge_mutex);

const struct sched_group_energy *cpu_core_energy(int cpu)
{
	struct sched_group_energy *sge;
	struct capacity_state *cs;
	struct upower_tbl *tbl;
	int i, nr;

	if (cpu < 0 || cpu >= nr_cpu_ids)
		return NULL;

	sge = &mtk_sge[cpu];
	mutex_lock(&mtk_sge_mutex);
	if (!sge->cap_states) {
		tbl = upower_get_core_tbl(cpu);
		nr = tbl ? tbl->row_num : 0;
		cs = nr ? kcalloc(nr, sizeof(*cs), GFP_KERNEL) : NULL;
		if (cs) {
			for (i = 0; i < nr; i++)
				cs[i].cap = tbl->row[i].cap;
			sge->nr_cap_states = nr;
			sge->cap_states = cs;
		}
	}
	mutex_unlock(&mtk_sge_mutex);

	return sge->cap_states ? sge : NULL;
}

/* ---- big task rotation (off until perfmgr turns it on) ---- */

#define ROTATION_THRESHOLD_NS	6000000
#define ROTATION_HEAVY_NR	4

struct mtk_rotate_work {
	struct work_struct w;
	struct task_struct *src_task;
	struct task_struct *dst_task;
	atomic_t busy;
};

static DEFINE_PER_CPU(struct mtk_rotate_work, mtk_rotate_works);
static unsigned int sysctl_sched_rotation_enable;
static bool mtk_rotation_uclamp;

void set_sched_rotation_enable(bool enable)
{
	WRITE_ONCE(sysctl_sched_rotation_enable, enable);
}

static void mtk_rotate_work_func(struct work_struct *work)
{
	struct mtk_rotate_work *wr =
		container_of(work, struct mtk_rotate_work, w);

	int src_cpu = task_cpu(wr->src_task);
	int dst_cpu = task_cpu(wr->dst_task);

	if (!migrate_swap(wr->src_task, wr->dst_task, dst_cpu, src_cpu)) {
		/* keep top-app at full clamp while big tasks are rotating */
		update_eas_uclamp_min(EAS_UCLAMP_KIR_BIG_TASK, CGROUP_TA, 100);
		WRITE_ONCE(mtk_rotation_uclamp, true);
		trace_sched_big_task_rotation(src_cpu, dst_cpu,
					      wr->src_task->pid,
					      wr->dst_task->pid, true, true);
	}
	put_task_struct(wr->src_task);
	put_task_struct(wr->dst_task);
	atomic_set(&wr->busy, 0);
}

static void mtk_rotate_reset_func(struct work_struct *work)
{
	update_eas_uclamp_min(EAS_UCLAMP_KIR_BIG_TASK, CGROUP_TA, 0);
	WRITE_ONCE(mtk_rotation_uclamp, false);
	trace_sched_big_task_rotation_reset(false);
}
static DECLARE_WORK(mtk_rotate_reset_work, mtk_rotate_reset_func);

static bool mtk_task_is_big(struct task_struct *p, int cpu)
{
	return p->sched_class == &fair_sched_class &&
	       READ_ONCE(p->se.avg.util_avg) * 1280 >=
	       capacity_orig_of(cpu) * 1024;
}

/*
 * When more big tasks run than there are big CPUs, swap the longest-waiting one
 * on a little CPU with the longest-running one on a bigger CPU.
 */
static void mtk_check_rotation(int src_cpu)
{
	u64 now, wait, max_wait = 0, max_run = 0;
	int i, heavy = 0, deserved = nr_cpu_ids, dst_cpu = nr_cpu_ids;
	struct mtk_rotate_work *wr;
	struct task_struct *src, *dst;

	/* drop the clamp once there are too few big tasks left to rotate */
	if (READ_ONCE(mtk_rotation_uclamp)) {
		rcu_read_lock();
		for_each_online_cpu(i) {
			src = rcu_dereference(cpu_rq(i)->curr);
			if (src && mtk_task_is_big(src, i))
				heavy++;
		}
		rcu_read_unlock();
		if (heavy < ROTATION_HEAVY_NR)
			queue_work(system_highpri_wq, &mtk_rotate_reset_work);
		heavy = 0;
	}

	if (!READ_ONCE(sysctl_sched_rotation_enable) || hmp_cpu_is_fastest(src_cpu))
		return;

	rcu_read_lock();
	now = ktime_get_ns();
	for_each_online_cpu(i) {
		src = rcu_dereference(cpu_rq(i)->curr);
		if (!src || !mtk_task_is_big(src, i))
			continue;
		heavy++;
		wait = now - src->mtk_enqueued_ts;
		if (hmp_cpu_is_slowest(i) && wait > max_wait) {
			max_wait = wait;
			deserved = i;
		}
	}
	if (heavy < ROTATION_HEAVY_NR || deserved != src_cpu)
		goto out;

	for_each_online_cpu(i) {
		struct rq *rq = cpu_rq(i);

		dst = rcu_dereference(rq->curr);
		if (capacity_orig_of(i) <= capacity_orig_of(src_cpu) ||
		    !dst || dst->sched_class != &fair_sched_class ||
		    rq->nr_running > 1)
			continue;
		wait = now - dst->mtk_enqueued_ts;
		if (wait >= ROTATION_THRESHOLD_NS && wait > max_run) {
			max_run = wait;
			dst_cpu = i;
		}
	}
	if (dst_cpu == nr_cpu_ids)
		goto out;

	src = rcu_dereference(cpu_rq(src_cpu)->curr);
	dst = rcu_dereference(cpu_rq(dst_cpu)->curr);
	wr = &per_cpu(mtk_rotate_works, src_cpu);
	if (!cpumask_test_cpu(dst_cpu, src->cpus_ptr) ||
	    !cpumask_test_cpu(src_cpu, dst->cpus_ptr) ||
	    atomic_cmpxchg(&wr->busy, 0, 1))
		goto out;

	get_task_struct(src);
	get_task_struct(dst);
	wr->src_task = src;
	wr->dst_task = dst;
	queue_work_on(src_cpu, system_highpri_wq, &wr->w);
	trace_sched_big_task_rotation(src_cpu, dst_cpu, src->pid, dst->pid,
				      false, READ_ONCE(mtk_rotation_uclamp));
out:
	rcu_read_unlock();
}

/* ---- run queue statistics ---- */

#ifdef CONFIG_MTK_SCHED_RQAVG_KS
static void probe_nr_running(void *data, struct rq *rq, int change)
{
	/* 4.14 passed the count before the change, and the change */
	sched_update_nr_prod(cpu_of(rq), rq->nr_running - change, change);
}

static void probe_after_enqueue(void *data, struct rq *rq,
				struct task_struct *p)
{
	p->mtk_enqueued_ts = ktime_get_ns();
	if (p->sched_class == &fair_sched_class && !p->mtk_rq_counted) {
		p->mtk_rq_counted = 1;
		sched_update_nr_heavy_prod(2, p, cpu_of(rq), 1, false);
	}
}

static void probe_after_dequeue(void *data, struct rq *rq,
				struct task_struct *p)
{
	if (p->mtk_rq_counted) {
		sched_update_nr_heavy_prod(3, p, cpu_of(rq), -1, false);
		p->mtk_rq_counted = 0;
	}
}
#endif

static void probe_tick(void *data, struct rq *rq)
{
	int cpu = cpu_of(rq);

#ifdef CONFIG_MTK_SCHED_RQAVG_KS
	{
		struct task_struct *curr;
		unsigned long flags;

		/* a running task can cross the heavy / over-utilised lines */
		raw_spin_lock_irqsave(&rq->lock, flags);
		curr = rq->curr;
		if (curr->mtk_rq_counted)
			sched_update_task_heavy(curr, cpu);
		raw_spin_unlock_irqrestore(&rq->lock, flags);

		sched_max_util_task_tracking();
	}
#endif
#ifdef CONFIG_MTK_SCHED_CPULOAD
	cal_cpu_load(cpu);
#endif
	mtk_check_rotation(cpu);

	if (cpu == cpumask_first(cpu_online_mask)) {
		unsigned long util = 0, cap = 0;
		int i;

		for_each_online_cpu(i) {
			util += get_cpu_util(i);
			cap += capacity_orig_of(i);
		}
		update_sched_hint(util, cap);
	}
}

#ifdef CONFIG_MTK_SCHED_BOOST
/* keep the load balancer from undoing a task's big/little preference */
static void probe_can_migrate(void *data, struct task_struct *p, int dst_cpu,
			      int *can_migrate)
{
	if (task_prefer_match(p, task_cpu(p)) && !task_prefer_match(p, dst_cpu))
		*can_migrate = 0;
}
#endif

static int __init mtk_sched_init(void)
{
	int cpu, ret = 0;

	for_each_possible_cpu(cpu)
		INIT_WORK(&per_cpu(mtk_rotate_works, cpu).w,
			  mtk_rotate_work_func);

#ifdef CONFIG_MTK_SCHED_RQAVG_KS
	ret |= register_trace_sched_update_nr_running_tp(probe_nr_running, NULL);
	ret |= register_trace_android_rvh_after_enqueue_task(probe_after_enqueue,
							     NULL);
	ret |= register_trace_android_rvh_after_dequeue_task(probe_after_dequeue,
							     NULL);
#endif
	ret |= register_trace_android_vh_scheduler_tick(probe_tick, NULL);
	ret |= register_trace_android_vh_map_util_freq(probe_map_util_freq, NULL);
#ifdef CONFIG_MTK_SCHED_BOOST
	ret |= register_trace_android_rvh_can_migrate_task(probe_can_migrate,
							   NULL);
#endif
	WARN_ON(ret);
	return 0;
}
late_initcall(mtk_sched_init);
