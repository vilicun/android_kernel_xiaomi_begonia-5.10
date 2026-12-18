// SPDX-License-Identifier: GPL-2.0
/*
 * Pox Kernel v4.0.0 Control & Manager Interface (Linux 5.10)
 *
 * Exposes the Pox Kernel Manager ABI on Linux 5.10:
 *   /proc/perfmgr/pox_config   - unified key=value control interface
 *   /sys/kernel/pox_thermal_off - thermal throttling override (0 at boot)
 *   /sys/kernel/pox_overclock  - GPU overclock request (0 0 0 at boot)
 *   /sys/kernel/pox_channel    - build channel string for Pox Manager
 */

#define pr_fmt(fmt) "[pox_control] " fmt

#include <linux/atomic.h>
#include <linux/capability.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/kobject.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/pox_control.h>
#include <linux/pox_sensors.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/uaccess.h>

#ifndef POX_CHANNEL_STR
#define POX_CHANNEL_STR "custom"
#endif

static DEFINE_MUTEX(pox_ctl_lock);

static int pox_gaming_mode;
static int pox_kprofiles_mode = 2;
static int pox_auto_kp = 1;
static int pox_health_calibration = 1;
static int pox_opp_voltage_guard = 1;
static int pox_battery_esr_mohm = 150;
static int pox_opp_sag_ceiling;
static int pox_thermal_gradient = 1000;
static int pox_hbm_mode;
static int pox_torch_brightness;
static int pox_color_mode = 1;
static int pox_color_reference = 1;
static int pox_touch_game_mode;
static int pox_touch_sensitivity;
static int pox_dt2w;
static atomic_t pox_dynamic_fsync = ATOMIC_INIT(0);
static atomic_t pox_usb_cdrom = ATOMIC_INIT(0);
static int pox_fast_charge = 1;
static int pox_charge_watt = 18;
static int pox_pd_min_watt = 5;

/* Thermal throttling off switch: always 0 at boot. */
static atomic_t pox_thermal_off = ATOMIC_INIT(0);

/* Overclock state: always 0 0 0 at boot. CPU stays stock; GPU accepts 0 / 821 / 835 / 850 MHz. */
static unsigned int pox_oc_little_khz;
static unsigned int pox_oc_big_khz;
static unsigned int pox_oc_gpu_khz;

int pox_gaming_mode_get(void)
{
	return READ_ONCE(pox_gaming_mode);
}
EXPORT_SYMBOL_GPL(pox_gaming_mode_get);

int pox_gaming_mode_set(int mode)
{
	if (mode < POX_GAMING_POWERSAVE || mode > POX_GAMING_CUSTOM)
		return -EINVAL;
	mutex_lock(&pox_ctl_lock);
	pox_gaming_mode = mode;
	mutex_unlock(&pox_ctl_lock);
	return 0;
}
EXPORT_SYMBOL_GPL(pox_gaming_mode_set);

int pox_kprofiles_mode_get(void)
{
	return READ_ONCE(pox_kprofiles_mode);
}
EXPORT_SYMBOL_GPL(pox_kprofiles_mode_get);

int pox_kprofiles_mode_set(int mode)
{
	if (mode < 0 || mode > 4)
		return -EINVAL;
	mutex_lock(&pox_ctl_lock);
	pox_kprofiles_mode = mode;
	mutex_unlock(&pox_ctl_lock);
	return 0;
}
EXPORT_SYMBOL_GPL(pox_kprofiles_mode_set);

int pox_usb_cdrom_get(void)
{
	return atomic_read(&pox_usb_cdrom);
}
EXPORT_SYMBOL_GPL(pox_usb_cdrom_get);

int pox_usb_cdrom_set(int mode)
{
	if (mode < 0 || mode > 1)
		return -EINVAL;
	atomic_set(&pox_usb_cdrom, mode);
	return 0;
}
EXPORT_SYMBOL_GPL(pox_usb_cdrom_set);

int pox_dynamic_fsync_get(void)
{
	return atomic_read(&pox_dynamic_fsync);
}
EXPORT_SYMBOL_GPL(pox_dynamic_fsync_get);

void pox_dynamic_fsync_set(int enable)
{
	atomic_set(&pox_dynamic_fsync, enable ? 1 : 0);
}
EXPORT_SYMBOL_GPL(pox_dynamic_fsync_set);

void tp_enable_doubleclick(bool state)
{
	WRITE_ONCE(pox_dt2w, state ? 1 : 0);
}
EXPORT_SYMBOL(tp_enable_doubleclick);

bool is_tp_doubleclick_enable(void)
{
	return !!READ_ONCE(pox_dt2w);
}
EXPORT_SYMBOL(is_tp_doubleclick_enable);

int pox_thermal_off_get(void)
{
	return atomic_read(&pox_thermal_off);
}
EXPORT_SYMBOL_GPL(pox_thermal_off_get);

unsigned int pox_oc_gpu_khz_get(void)
{
	return READ_ONCE(pox_oc_gpu_khz);
}
EXPORT_SYMBOL_GPL(pox_oc_gpu_khz_get);

static bool pox_gpu_khz_allowed(unsigned int khz)
{
	return khz == 0 || khz == 821000 || khz == 835000 || khz == 850000;
}

static int pox_overclock_apply(unsigned int little, unsigned int big, unsigned int gpu)
{
	/* MT6785 CPU stays stock; only factory-voltage GPU steps up to 850 MHz are valid. */
	if (little != 0 || big != 0)
		return -EINVAL;
	if (!pox_gpu_khz_allowed(gpu))
		return -EINVAL;

	mutex_lock(&pox_ctl_lock);
	pox_oc_little_khz = 0;
	pox_oc_big_khz = 0;
	pox_oc_gpu_khz = gpu;
	mutex_unlock(&pox_ctl_lock);
	return 0;
}

static ssize_t pox_thermal_off_show(struct kobject *kobj,
				    struct kobj_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%d\n", atomic_read(&pox_thermal_off));
}

static ssize_t pox_thermal_off_store(struct kobject *kobj,
				     struct kobj_attribute *attr,
				     const char *buf, size_t count)
{
	unsigned int val;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	ret = kstrtouint(buf, 10, &val);
	if (ret || val > 1)
		return -EINVAL;
	atomic_set(&pox_thermal_off, (int)val);
	return count;
}

static struct kobj_attribute pox_thermal_off_attr =
	__ATTR(pox_thermal_off, 0644, pox_thermal_off_show, pox_thermal_off_store);

static ssize_t pox_overclock_show(struct kobject *kobj,
				  struct kobj_attribute *attr, char *buf)
{
	ssize_t len;

	mutex_lock(&pox_ctl_lock);
	len = scnprintf(buf, PAGE_SIZE, "%u %u %u\n",
			pox_oc_little_khz, pox_oc_big_khz, pox_oc_gpu_khz);
	mutex_unlock(&pox_ctl_lock);
	return len;
}

static ssize_t pox_overclock_store(struct kobject *kobj,
				   struct kobj_attribute *attr,
				   const char *buf, size_t count)
{
	unsigned int little, big, gpu;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (sscanf(buf, "%u %u %u", &little, &big, &gpu) != 3)
		return -EINVAL;
	ret = pox_overclock_apply(little, big, gpu);
	return ret ? ret : count;
}

static struct kobj_attribute pox_overclock_attr =
	__ATTR(pox_overclock, 0644, pox_overclock_show, pox_overclock_store);

static ssize_t pox_channel_show(struct kobject *kobj,
				struct kobj_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%s\n", POX_CHANNEL_STR);
}

static struct kobj_attribute pox_channel_attr =
	__ATTR(pox_channel, 0444, pox_channel_show, NULL);

static int pox_config_show(struct seq_file *m, void *v)
{
	mutex_lock(&pox_ctl_lock);
	seq_printf(m, "gaming_mode=%d\n", pox_gaming_mode);
	seq_printf(m, "kprofiles_mode=%d\n", pox_kprofiles_mode);
	seq_printf(m, "auto_kp=%d\n", pox_auto_kp);
	seq_printf(m, "health_calibration=%d\n", pox_health_calibration);
	seq_printf(m, "opp_voltage_guard=%d\n", pox_opp_voltage_guard);
	seq_printf(m, "battery_esr_mohm=%d\n", pox_battery_esr_mohm);
	seq_printf(m, "opp_sag_ceiling=%d\n", pox_opp_sag_ceiling);
	seq_printf(m, "thermal_gradient=%d\n", pox_thermal_gradient);
	seq_printf(m, "hbm_mode=%d\n", pox_hbm_mode);
	seq_printf(m, "torch_brightness=%d\n", pox_torch_brightness);
	seq_printf(m, "color_mode=%d\n", pox_color_mode);
	seq_printf(m, "color_reference=%d\n", pox_color_reference);
	seq_printf(m, "touch_game_mode=%d\n", pox_touch_game_mode);
	seq_printf(m, "touch_sensitivity=%d\n", pox_touch_sensitivity);
	seq_printf(m, "dt2w=%d\n", pox_dt2w);
	seq_printf(m, "dynamic_fsync=%d\n", atomic_read(&pox_dynamic_fsync));
	seq_printf(m, "usb_cdrom=%d\n", atomic_read(&pox_usb_cdrom));
	seq_printf(m, "fast_charge=%d\n", pox_fast_charge);
	seq_printf(m, "charge_watt=%d\n", pox_charge_watt);
	seq_printf(m, "pd_min_watt=%d\n", pox_pd_min_watt);
	seq_printf(m, "thermal_off=%d\n", atomic_read(&pox_thermal_off));
	seq_printf(m, "overclock=%u %u %u\n",
		   pox_oc_little_khz, pox_oc_big_khz, pox_oc_gpu_khz);
	mutex_unlock(&pox_ctl_lock);
	return 0;
}

static int pox_config_open(struct inode *inode, struct file *file)
{
	return single_open(file, pox_config_show, NULL);
}

static ssize_t pox_config_write(struct file *file, const char __user *ubuf,
				size_t count, loff_t *ppos)
{
	char kbuf[256];
	char *p, *eq;
	int val;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (count == 0 || count >= sizeof(kbuf))
		return -EINVAL;
	if (copy_from_user(kbuf, ubuf, count))
		return -EFAULT;
	kbuf[count] = '\0';

	p = strim(kbuf);
	eq = strchr(p, '=');
	if (!eq)
		return -EINVAL;
	*eq++ = '\0';

	if (!strcmp(p, "overclock")) {
		unsigned int l, b, g;
		int ret;

		if (sscanf(eq, "%u %u %u", &l, &b, &g) != 3)
			return -EINVAL;
		ret = pox_overclock_apply(l, b, g);
		return ret ? ret : count;
	}

#ifdef CONFIG_POX_SENSORS
	if (!strcmp(p, "sensors")) {
		int ret = pox_sensors_apply(eq);
		return ret ? ret : count;
	}
#endif

	if (kstrtoint(eq, 10, &val))
		return -EINVAL;

	if (!strcmp(p, "gaming_mode")) {
		int ret = pox_gaming_mode_set(val);
		return ret ? ret : count;
	} else if (!strcmp(p, "kprofiles_mode")) {
		int ret = pox_kprofiles_mode_set(val);
		return ret ? ret : count;
	} else if (!strcmp(p, "usb_cdrom")) {
		int ret = pox_usb_cdrom_set(val);
		return ret ? ret : count;
	} else if (!strcmp(p, "dynamic_fsync")) {
		pox_dynamic_fsync_set(val);
		return count;
	} else if (!strcmp(p, "thermal_off")) {
		if (val < 0 || val > 1)
			return -EINVAL;
		atomic_set(&pox_thermal_off, val);
		return count;
	}

	mutex_lock(&pox_ctl_lock);
	if (!strcmp(p, "auto_kp"))
		pox_auto_kp = !!val;
	else if (!strcmp(p, "health_calibration"))
		pox_health_calibration = clamp(val, 0, 3);
	else if (!strcmp(p, "opp_voltage_guard"))
		pox_opp_voltage_guard = !!val;
	else if (!strcmp(p, "hbm_mode"))
		pox_hbm_mode = clamp(val, 0, 3);
	else if (!strcmp(p, "torch_brightness"))
		pox_torch_brightness = clamp(val, 0, 100);
	else if (!strcmp(p, "color_mode"))
		pox_color_mode = clamp(val, 0, 4);
	else if (!strcmp(p, "color_reference"))
		pox_color_reference = !!val;
	else if (!strcmp(p, "touch_game_mode"))
		pox_touch_game_mode = !!val;
	else if (!strcmp(p, "touch_sensitivity"))
		pox_touch_sensitivity = clamp(val, 0, 2);
	else if (!strcmp(p, "dt2w"))
		pox_dt2w = !!val;
	else if (!strcmp(p, "fast_charge"))
		pox_fast_charge = !!val;
	else if (!strcmp(p, "charge_watt"))
		pox_charge_watt = clamp(val, 5, 18);
	else if (!strcmp(p, "pd_min_watt"))
		pox_pd_min_watt = clamp(val, 5, 18);
	else {
		mutex_unlock(&pox_ctl_lock);
		return -EINVAL;
	}
	mutex_unlock(&pox_ctl_lock);
	return count;
}

static const struct proc_ops pox_config_proc_ops = {
	.proc_open	= pox_config_open,
	.proc_read	= seq_read,
	.proc_write	= pox_config_write,
	.proc_lseek	= seq_lseek,
	.proc_release	= single_release,
};

static struct proc_dir_entry *pox_perfmgr_dir;

static int __init pox_control_init(void)
{
	int ret;

	pox_perfmgr_dir = proc_mkdir("perfmgr", NULL);
	if (pox_perfmgr_dir)
		proc_create("pox_config", 0644, pox_perfmgr_dir, &pox_config_proc_ops);

	ret = sysfs_create_file(kernel_kobj, &pox_thermal_off_attr.attr);
	if (ret)
		pr_warn("pox_thermal_off sysfs failed: %d\n", ret);

#ifdef CONFIG_POX_OVERCLOCK
	ret = sysfs_create_file(kernel_kobj, &pox_overclock_attr.attr);
	if (ret)
		pr_warn("pox_overclock sysfs failed: %d\n", ret);
#endif

	ret = sysfs_create_file(kernel_kobj, &pox_channel_attr.attr);
	if (ret)
		pr_warn("pox_channel sysfs failed: %d\n", ret);

	pr_info("Pox v4.0.0 control interface initialized (channel=%s)\n", POX_CHANNEL_STR);
	return 0;
}
late_initcall(pox_control_init);
