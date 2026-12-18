/* SPDX-License-Identifier: GPL-2.0 */
/*
 * What the MediaTek 4.14 scheduler offered to the vendor drivers, on top of the
 * 5.10 scheduler. Every knob below defaults to "no effect".
 */
#ifndef _LINUX_SCHED_MTK_VENDOR_H
#define _LINUX_SCHED_MTK_VENDOR_H

#include <linux/types.h>
#include <linux/cpumask.h>

struct task_struct;

enum SCHED_LB_TYPE {
	SCHED_HMP_LB = 0,
	SCHED_EAS_LB,
	SCHED_HYBRID_LB,
	SCHED_UNKNOWN_LB
};

/* cpu cgroup knobs; idx is ROOT, FG, BG, TA, RT as in mt-plat/eas_ctrl.h */
enum mtk_tg_knob {
	MTK_TG_UCLAMP_MIN,	/* 0..1024 */
	MTK_TG_BOOST,		/* percent */
	MTK_TG_PREFER_IDLE,	/* 0/1 */
};

struct capacity_state {
	unsigned long cap;
};

struct sched_group_energy {
	int nr_cap_states;
	struct capacity_state *cap_states;
};

/* kernel/sched/fair.c */
extern unsigned int mtk_capacity_margin;
extern unsigned int sysctl_sched_sync_hint_enable;
extern unsigned int sysctl_sched_isolation_hint_enable;
extern int mtk_sched_lb_type;

/* kernel/sched/core.c */
extern int stune_task_threshold;
int mtk_tg_set(int idx, enum mtk_tg_knob knob, int val);
int mtk_tg_get(int idx, enum mtk_tg_knob knob);
int mtk_task_boost(struct task_struct *p);

/* kernel/cgroup/cpuset.c */
void set_user_space_global_cpuset(struct cpumask *global_cpus, int cgroup_id);
void unset_user_space_global_cpuset(int cgroup_id);

/* kernel/sched/cpufreq_schedutil.c */
int schedutil_set_down_rate_limit_us(int cpu, unsigned int rate_limit_us);
int schedutil_set_up_rate_limit_us(int cpu, unsigned int rate_limit_us);
extern void (*cpufreq_notifier_fp)(int cluster_id, unsigned long freq);

/* drivers/misc/mediatek/sched */
int uclamp_min_pct_for_perf_idx(int idx, int pct);
int boost_write_for_perf_idx(int idx, int boost_value);
int prefer_idle_for_perf_idx(int idx, int prefer_idle);
int group_boost_read(int idx);
int group_prefer_idle_read(int idx);
int set_stune_task_threshold(int threshold);
int schedtune_task_boost(struct task_struct *p);
int set_task_util_min_pct(pid_t pid, unsigned int pct);
void set_capacity_margin(unsigned int margin);
unsigned int get_capacity_margin(void);
void set_sched_rotation_enable(bool enable);

int sched_isolate_cpu(int cpu);
int sched_deisolate_cpu(int cpu);
void mtk_cpu_isolated_mask(struct cpumask *mask);

unsigned int hmp_cpu_is_slowest(int cpu);
unsigned int hmp_cpu_is_fastest(int cpu);
bool is_intra_domain(int prev, int target);
unsigned long arch_get_max_cpu_capacity(int cpu);
int arch_is_smp(void);
int arch_is_multi_cluster(void);

const struct sched_group_energy *cpu_core_energy(int cpu);
unsigned long get_cpu_util(int cpu);
unsigned long capacity_curr_of(int cpu);
unsigned long topology_cur_cpu_capacity(int cpu);
void get_task_util(struct task_struct *p, unsigned long *util,
		   unsigned long *boost_util);
unsigned long boosted_cpu_util(int cpu, unsigned long other_util);

int select_task_prefer_cpu(struct task_struct *p, int new_cpu);
int task_prefer_match(struct task_struct *p, int cpu);

#endif
