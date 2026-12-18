/* SPDX-License-Identifier: GPL-2.0 */
/* Tracepoints of the MediaTek 4.14 scheduler that the vendor drivers emit */
#undef TRACE_SYSTEM
#define TRACE_SYSTEM mtk_sched

#if !defined(_TRACE_MTK_SCHED_H) || defined(TRACE_HEADER_MULTI_READ)
#define _TRACE_MTK_SCHED_H

#include <linux/sched.h>
#include <linux/tracepoint.h>

TRACE_EVENT(sched_ctl_walt,

	TP_PROTO(unsigned int user, int walted),

	TP_ARGS(user, walted),

	TP_STRUCT__entry(
		__field(unsigned int, user)
		__field(int, walted)
	),

	TP_fast_assign(
		__entry->user = user;
		__entry->walted = walted;
	),

	TP_printk("user_mask=0x%x walted=%d", __entry->user, __entry->walted)
);

TRACE_EVENT(sched_heavy_task,

	TP_PROTO(const char *s),

	TP_ARGS(s),

	TP_STRUCT__entry(
		__string(s, s)
	),

	TP_fast_assign(
		__assign_str(s, s);
	),

	TP_printk("%s", __get_str(s))
);

TRACE_EVENT(sched_avg_heavy_task,

	TP_PROTO(int last_poll1, int last_poll2,
		 int avg, int cluster_id, int max),

	TP_ARGS(last_poll1, last_poll2, avg, cluster_id, max),

	TP_STRUCT__entry(
		__field(int, last_poll1)
		__field(int, last_poll2)
		__field(int, avg)
		__field(int, cid)
		__field(int, max)
	),

	TP_fast_assign(
		__entry->last_poll1 = last_poll1;
		__entry->last_poll2 = last_poll2;
		__entry->avg = avg;
		__entry->cid = cluster_id;
		__entry->max = max;
	),

	TP_printk("last_poll1=%d last_poll2=%d, avg=%d, max:%d, cid:%d",
		  __entry->last_poll1, __entry->last_poll2, __entry->avg,
		  __entry->max, __entry->cid)
);

TRACE_EVENT(sched_avg_heavy_nr,

	TP_PROTO(int invoker, int nr_heavy,
		 long long int diff, int ack_cap, int cpu),

	TP_ARGS(invoker, nr_heavy, diff, ack_cap, cpu),

	TP_STRUCT__entry(
		__field(int, invoker)
		__field(int, nr_heavy)
		__field(long long int, diff)
		__field(int, ack_cap)
		__field(int, cpu)
	),

	TP_fast_assign(
		__entry->invoker = invoker;
		__entry->nr_heavy = nr_heavy;
		__entry->diff = diff;
		__entry->ack_cap = ack_cap;
		__entry->cpu = cpu;
	),

	TP_printk("invoker=%d nr_heavy=%d time diff:%lld ack_cap:%d cpu:%d",
		  __entry->invoker, __entry->nr_heavy, __entry->diff,
		  __entry->ack_cap, __entry->cpu)
);

TRACE_EVENT(sched_avg_heavy_time,

	TP_PROTO(long long int time_period,
		 long long int last_get_heavy_time, int cid),

	TP_ARGS(time_period, last_get_heavy_time, cid),

	TP_STRUCT__entry(
		__field(long long int, time_period)
		__field(long long int, last_get_heavy_time)
		__field(int, cid)
	),

	TP_fast_assign(
		__entry->time_period = time_period;
		__entry->last_get_heavy_time = last_get_heavy_time;
		__entry->cid = cid;
	),

	TP_printk("time_period:%lld last_get_heavy_time:%lld cid:%d",
		  __entry->time_period, __entry->last_get_heavy_time,
		  __entry->cid)
);

TRACE_EVENT(sched_set_cpuprefer,

	TP_PROTO(struct task_struct *tsk),

	TP_ARGS(tsk),

	TP_STRUCT__entry(
		__array(char, comm, TASK_COMM_LEN)
		__field(pid_t, pid)
		__field(int, cpu_prefer)
	),

	TP_fast_assign(
		memcpy(__entry->comm, tsk->comm, TASK_COMM_LEN);
		__entry->pid = tsk->pid;
#ifdef CONFIG_MEDIATEK_SOLUTION
		__entry->cpu_prefer = tsk->cpu_prefer;
#else
		__entry->cpu_prefer = 0;
#endif
	),

	TP_printk("pid=%d comm=%s cpu_prefer=%d",
		  __entry->pid, __entry->comm, __entry->cpu_prefer)
);

TRACE_EVENT(sched_big_task_rotation,

	TP_PROTO(int src_cpu, int dst_cpu, int src_pid, int dst_pid,
		 int fin, int set_uclamp),

	TP_ARGS(src_cpu, dst_cpu, src_pid, dst_pid, fin, set_uclamp),

	TP_STRUCT__entry(
		__field(int, src_cpu)
		__field(int, dst_cpu)
		__field(int, src_pid)
		__field(int, dst_pid)
		__field(int, fin)
		__field(int, set_uclamp)
	),

	TP_fast_assign(
		__entry->src_cpu = src_cpu;
		__entry->dst_cpu = dst_cpu;
		__entry->src_pid = src_pid;
		__entry->dst_pid = dst_pid;
		__entry->fin = fin;
		__entry->set_uclamp = set_uclamp;
	),

	TP_printk("src_cpu=%d dst_cpu=%d src_pid=%d dst_pid=%d fin=%d set=%d",
		  __entry->src_cpu, __entry->dst_cpu, __entry->src_pid,
		  __entry->dst_pid, __entry->fin, __entry->set_uclamp)
);

TRACE_EVENT(sched_big_task_rotation_reset,

	TP_PROTO(int set_uclamp),

	TP_ARGS(set_uclamp),

	TP_STRUCT__entry(
		__field(int, set_uclamp)
	),

	TP_fast_assign(
		__entry->set_uclamp = set_uclamp;
	),

	TP_printk("set_uclamp=%d", __entry->set_uclamp)
);

#endif /* _TRACE_MTK_SCHED_H */

/* This part must be outside protection */
#undef TRACE_INCLUDE_PATH
#define TRACE_INCLUDE_PATH trace/events
#include <trace/define_trace.h>
