/* SPDX-License-Identifier: GPL-2.0 */
#ifndef TEEI_DMA_H
#define TEEI_DMA_H

#include <linux/gfp.h>

/* SMC32 passes physical addresses. GFP_DMA falls back to Normal without ZONE_DMA. */
#if defined(CONFIG_ZONE_DMA32) && !defined(CONFIG_ZONE_DMA)
#define TEEI_GFP_DMA GFP_DMA32
#else
#define TEEI_GFP_DMA GFP_DMA
#endif

#endif
