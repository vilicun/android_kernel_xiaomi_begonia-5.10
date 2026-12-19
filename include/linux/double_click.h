/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _DOUBLE_CLICK_H
#define _DOUBLE_CLICK_H

#include <linux/kconfig.h>
#include <linux/types.h>

#if IS_REACHABLE(CONFIG_TOUCHSCREEN_DOUBLE_CLICK)
void tp_enable_doubleclick(bool state);
bool is_tp_doubleclick_enable(void);
#else
/* No reachable touchscreen can request gesture wake for the panel. */
static inline bool is_tp_doubleclick_enable(void)
{
	return false;
}
#endif

#endif
