// SPDX-License-Identifier: GPL-2.0
/* Optional MT6785 bring-up tracing. Only use with a RAM-only /init. */
#include <linux/init.h>
#include <linux/kernel.h>
#include <mt-plat/mtk_rtc.h>
#include <linux/sched.h>
#include <linux/sched/debug.h>
#include <linux/sched/task.h>
#include <linux/workqueue.h>

static struct task_struct *boot_task;
static unsigned int samples;
static bool ram_only __initdata;

static int __init begonia_ram_only(char *arg)
{
	ram_only = !strcmp(arg, "1");
	return 1;
}
__setup("begonia_ram_only=", begonia_ram_only);

static void begonia_sample(struct work_struct *work);
static DECLARE_DELAYED_WORK(boot_work, begonia_sample);

static void begonia_sample(struct work_struct *work)
{
	pr_emerg("begonia-diag: PID 1 sample %u\n", ++samples);
	sched_show_task(boot_task);

	if (samples < 4) {
		schedule_delayed_work(&boot_work, 10 * HZ);
		return;
	}

	pr_emerg("begonia-diag: requesting recovery\n");
	put_task_struct(boot_task);
	/* A normal restart does not trigger the bootloader crash log copy. */
	rtc_mark_recovery();
	panic("begonia-diag: end of RAM-only sampling");
}

static int __init begonia_boot_diag_init(void)
{
	if (!ram_only)
		return 0;
	if (current->pid != 1)
		return -EINVAL;

	get_task_struct(current);
	boot_task = current;
	pr_info("begonia-diag: RAM-only boot, requesting recovery in 50s\n");
	schedule_delayed_work(&boot_work, 20 * HZ);
	return 0;
}
core_initcall(begonia_boot_diag_init);
