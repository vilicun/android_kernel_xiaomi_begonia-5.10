/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Pox Kernel v4.0.0 Control & Manager ABI (Linux 5.10)
 */
#ifndef _LINUX_POX_CONTROL_H
#define _LINUX_POX_CONTROL_H

#include <linux/types.h>

#define POX_GAMING_POWERSAVE	(-1)
#define POX_GAMING_DISABLED	0
#define POX_GAMING_ENABLED	1
#define POX_GAMING_EXTREME	2
#define POX_GAMING_CUSTOM	3

#ifdef CONFIG_POX_CONTROL
int pox_gaming_mode_get(void);
int pox_gaming_mode_set(int mode);
int pox_kprofiles_mode_get(void);
int pox_kprofiles_mode_set(int mode);
int pox_usb_cdrom_get(void);
int pox_usb_cdrom_set(int mode);
int pox_dynamic_fsync_get(void);
void pox_dynamic_fsync_set(int enable);
int pox_thermal_off_get(void);
unsigned int pox_oc_gpu_khz_get(void);
#else
static inline int pox_gaming_mode_get(void) { return 0; }
static inline int pox_gaming_mode_set(int mode) { return -ENODEV; }
static inline int pox_kprofiles_mode_get(void) { return 0; }
static inline int pox_kprofiles_mode_set(int mode) { return -ENODEV; }
static inline int pox_usb_cdrom_get(void) { return 0; }
static inline int pox_usb_cdrom_set(int mode) { return -ENODEV; }
static inline int pox_dynamic_fsync_get(void) { return 0; }
static inline void pox_dynamic_fsync_set(int enable) {}
static inline int pox_thermal_off_get(void) { return 0; }
static inline unsigned int pox_oc_gpu_khz_get(void) { return 0; }
#endif

#endif /* _LINUX_POX_CONTROL_H */
