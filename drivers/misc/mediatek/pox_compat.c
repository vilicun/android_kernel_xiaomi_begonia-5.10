// SPDX-License-Identifier: GPL-2.0
/*
 * setup_timer(timer, fn, data) for the 4.14 vendor drivers. 5.10 timers carry
 * no data word, so keep (timer, fn, data) here and dispatch through one handler.
 */
#include <linux/vmalloc.h>
#include <linux/mm.h>
#include <linux/export.h>
#include <linux/cpumask.h>
#include <linux/topology.h>
#include <linux/spinlock.h>
#include <linux/timer.h>
#include <linux/bug.h>

#define POX_TIMERS 192

static struct {
	struct timer_list *timer;
	void (*fn)(unsigned long data);
	unsigned long data;
} pox_timers[POX_TIMERS];
static DEFINE_SPINLOCK(pox_timer_lock);

static void pox_timer_dispatch(struct timer_list *t)
{
	void (*fn)(unsigned long data) = NULL;
	unsigned long data = 0, flags;
	int i;

	spin_lock_irqsave(&pox_timer_lock, flags);
	for (i = 0; i < POX_TIMERS; i++) {
		if (pox_timers[i].timer == t) {
			fn = pox_timers[i].fn;
			data = pox_timers[i].data;
			break;
		}
	}
	spin_unlock_irqrestore(&pox_timer_lock, flags);
	if (fn)
		fn(data);
}

static void pox_arm(struct timer_list *t, void (*fn)(unsigned long),
		    unsigned long data, unsigned int tflags)
{
	unsigned long flags;
	int i, free = -1;

	spin_lock_irqsave(&pox_timer_lock, flags);
	for (i = 0; i < POX_TIMERS; i++) {
		if (pox_timers[i].timer == t)
			break;
		if (free < 0 && !pox_timers[i].timer)
			free = i;
	}
	if (i == POX_TIMERS)
		i = free;
	if (i >= 0) {
		pox_timers[i].timer = t;
		pox_timers[i].fn = fn;
		pox_timers[i].data = data;
	}
	spin_unlock_irqrestore(&pox_timer_lock, flags);
	WARN_ON(i < 0);
	timer_setup(t, pox_timer_dispatch, tflags);
}

void pox_setup_timer(struct timer_list *t, void (*fn)(unsigned long), unsigned long data)
{
	pox_arm(t, fn, data, 0);
}
EXPORT_SYMBOL_GPL(pox_setup_timer);

void pox_setup_deferrable_timer(struct timer_list *t, void (*fn)(unsigned long),
				unsigned long data)
{
	pox_arm(t, fn, data, TIMER_DEFERRABLE);
}
EXPORT_SYMBOL_GPL(pox_setup_deferrable_timer);

/* cluster = physical package in the 5.10 CPU topology */
int arch_get_cluster_id(unsigned int cpu)
{
	return topology_physical_package_id(cpu);
}
EXPORT_SYMBOL_GPL(arch_get_cluster_id);

int arch_get_nr_clusters(void)
{
	unsigned int cpu;
	int max = 0;

	for_each_possible_cpu(cpu)
		max = max_t(int, max, topology_physical_package_id(cpu));
	return max + 1;
}
EXPORT_SYMBOL_GPL(arch_get_nr_clusters);

void arch_get_cluster_cpus(struct cpumask *cpus, int cluster_id)
{
	unsigned int cpu;

	cpumask_clear(cpus);
	for_each_possible_cpu(cpu)
		if (topology_physical_package_id(cpu) == cluster_id)
			cpumask_set_cpu(cpu, cpus);
}
EXPORT_SYMBOL_GPL(arch_get_cluster_cpus);
