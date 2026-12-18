/*
 * Copyright (C) 2016 MediaTek Inc.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See http://www.gnu.org/licenses/gpl-2.0.html for more details.
 */
#define pr_fmt(fmt) "ZMC: " fmt
#define CONFIG_MTK_ZONE_MOVABLE_CMA_DEBUG

#include <linux/types.h>
#include <linux/of.h>
#include <linux/mm.h>
#include <linux/of_reserved_mem.h>
#include <linux/cma.h>
#include <linux/printk.h>
#include <linux/memblock.h>
#include <linux/page-isolation.h>

#include "mt-plat/mtk_meminfo.h"
#include "single_cma.h"

static struct cma *cma[MAX_CMA_AREAS];
static phys_addr_t movable_min = ULONG_MAX;
static phys_addr_t movable_max;

#if defined(CONFIG_MTK_MEMORY_LOWPOWER) || \
	!defined(CONFIG_ARM64)
phys_addr_t zmc_max_zone_dma_phys = 0xc0000000ULL;
#else
phys_addr_t zmc_max_zone_dma_phys = 0x100000000ULL;
#endif

bool zmc_reserved_mem_inited;

#define END_OF_REGISTER ((void *)(0x7a6d63))
enum ZMC_ZONE_ORDER {
	ZMC_LOCATE_MOVABLE,
	ZMC_LOCATE_NORMAL,
	NR_ZMC_LOCATIONS,
};
static struct single_cma_registration __initdata
		*single_cma_list[NR_ZMC_LOCATIONS][4] = {
	/* CMA region need to locate at NORMAL zone */
	[ZMC_LOCATE_NORMAL] = {
#ifdef CONFIG_MTK_MEMORY_LOWPOWER
		&memory_lowpower_registration,
#endif
		END_OF_REGISTER
	},
	/* MOVABLE, instead */
	[ZMC_LOCATE_MOVABLE] = {
#ifdef CONFIG_MTK_SSMR
		&memory_ssmr_registration,
#endif
		END_OF_REGISTER
	},
};

#ifdef CONFIG_MTK_MEMORY_LOWPOWER
/* 512MB alignment for DRAM size > 4GB */
#define ZMC_CHECK_FIX_ALIGNMENT	(0x20000000ULL)
/*
 * Resize ZMC base & size according to total physical size (T).
 * After resizing, zmc_max_zone_dma_phys will be,
 * 0xc0000000 if T <= 4GB
 * 0xc0000000 ~ 0x100000000 if 4GB < T <= 6GB
 * 0x100000000 if T > 6GB
 */
static void __init check_and_fix_base(struct reserved_mem *rmem,
		phys_addr_t total_phys_size)
{
	phys_addr_t new_zmc_base, return_size;

	pr_info("%s: total phys size: %pa\n", __func__, &total_phys_size);

	/* No need to fix if the size of DRAM is less or equal to 4GB */
	if (total_phys_size <= 0x100000000ULL)
		return;

	/* Find a new base */
	new_zmc_base = round_up(
			memblock_start_of_DRAM() + (total_phys_size >> 1),
			ZMC_CHECK_FIX_ALIGNMENT);

	/* Don't exceed the limitation of DMA zone */
	zmc_max_zone_dma_phys = new_zmc_base = min(new_zmc_base,
			(phys_addr_t)(1ULL << 32));

	/* Resize it */
	if (rmem->base < new_zmc_base) {
		return_size = new_zmc_base - rmem->base;
		memblock_free(rmem->base, return_size);
		memblock_add(rmem->base, return_size);
		rmem->base = new_zmc_base;
		rmem->size -= return_size;
		pr_info("%s: new base: %pa, new size: %pa\n",
				__func__, &rmem->base, &rmem->size);
	}
}
#else	/* !CONFIG_MTK_MEMORY_LOWPOWER */
static void __init check_and_fix_base(struct reserved_mem *rmem,
		phys_addr_t total_phys_size)
{
	/* do nothing */
}
#endif

#ifdef CONFIG_MTK_MEMORY_LOWPOWER
static bool __init zmc_is_the_last(struct reserved_mem *rmem)
{
	phys_addr_t phys_end = memblock_end_of_DRAM();
	phys_addr_t rmem_end_max = rmem->base + rmem->size +
		(pageblock_nr_pages << PAGE_SHIFT);

	pr_info("%s: phys end: %pa, rmem end max: %pa\n",
			__func__, &phys_end, &rmem_end_max);

	if (rmem_end_max >= phys_end)
		return true;

	return false;
}
#endif

static int __init zmc_memory_init(struct reserved_mem *rmem)
{
	int ret;
	int order, i;
	int cma_area_count = 0;
	phys_addr_t zmc_size = rmem->size;
	phys_addr_t total_phys_size = memblock_phys_mem_size();

	pr_info("%s, name: %s, base: %pa, size: %pa\n", __func__,
			rmem->name, &rmem->base, &rmem->size);

#ifdef CONFIG_MTK_MEMORY_LOWPOWER
	if (!zmc_is_the_last(rmem)) {
		pr_info("[Fail] ZMC is not the last\n");
		memblock_free(rmem->base, rmem->size);
		memblock_add(rmem->base, rmem->size);
		return -1;
	}
#endif

	check_and_fix_base(rmem, total_phys_size);

	/*
	 * Init CMAs -
	 * dts range: |...............................|
	 *             r->base
	 *                            r->base + r->size
	 *
	 * init order:                <---accu_size---|
	 */
	for (order = 0; order < NR_ZMC_LOCATIONS; order++) {
		struct single_cma_registration *p;

		pr_info("Start to zone: %d\n", order);
		for (i = 0; i < ARRAY_SIZE(single_cma_list[order]); i++) {
			phys_addr_t start, end;

			p = single_cma_list[order][i];
			if (p == END_OF_REGISTER)
				break;

			if (p->preinit) {
				if (p->preinit(rmem))
					break;
			}

			end = rmem->base + rmem->size;
			pr_info("::[%s]: size: %pa, align: %pa\n",
					p->name, &p->size, &p->align);
			pr_info("::[%pa-%pa] remain of rmem\n",
					&rmem->base, &end);

			if (p->flag & ZMC_ALLOC_ALL)
				start = rmem->base;
			else {
				phys_addr_t alignment;

				/* cma alignment */
				alignment = PAGE_SIZE <<
					max(MAX_ORDER - 1, pageblock_order);
				alignment = max(p->align, alignment);

				start = round_down(rmem->base +
						   rmem->size -
						   p->size, alignment);

				if (start < rmem->base) {
					pr_info("::[Reserve fail]: insufficient memory.\n");
					pr_info("::[%pa - %pa] remain of rmem\n",
							&rmem->base, &end);
					pr_info("::[%pa - %pa] to cma init\n",
							&start, &end);
					continue;
				}
			}

			pr_info("::cma_init_reserved_mem - [%pa - %pa]\n",
					&start, &end);
			ret = cma_init_reserved_mem(start,
						    end - start,
						    0,
						    rmem->name,
						    &cma[cma_area_count]);
			if (ret) {
				pr_info(":: %s cma failed at %d, ret: %d\n",
						__func__, cma_area_count, ret);
				continue;
			}

			if (p->flag & ZMC_ALLOC_ALL)
				p->size = zmc_size;
			else
				p->size = end - start;

			rmem->size -= end - start;

			if (order == ZMC_LOCATE_MOVABLE) {
				movable_min = min(movable_min, start);
				movable_max = max(movable_max, end);
				pr_info("===> MOVABLE ZONE: Update range[%pa,%pa)\n",
						&movable_min, &movable_max);
			}

			if (p->init)
				p->init(cma[cma_area_count]);

			cma_area_count++;
			zmc_reserved_mem_inited = true;
			pr_info("::[PASS]: %s[%pa-%pa] (rmem->size=%pa)\n",
					p->name, &start, &end, &rmem->size);
		}
	}

	/* Putback remaining rmem to memblock.memory */
	if (rmem->size > 0) {
		memblock_free(rmem->base, rmem->size);
		memblock_add(rmem->base, rmem->size);
	}

	return 0;
}
RESERVEDMEM_OF_DECLARE(zone_movable_cma_init, "mediatek,zone_movable_cma",
			zmc_memory_init);

bool is_zmc_inited(void)
{
	return zmc_reserved_mem_inited;
}

void zmc_get_range(phys_addr_t *base, phys_addr_t *size)
{
	if (movable_max > movable_min) {
		pr_info("Query return: [%pa,%pa)\n",
				&movable_min, &movable_max);
		*base = movable_min;
		*size = movable_max - movable_min;
	} else {
		*base = *size = 0;
	}
}

struct page *zmc_cma_alloc(struct cma *cma, int count,
		unsigned int align, struct single_cma_registration *p)
{
	zmc_notifier_call_chain(ZMC_EVENT_ALLOC_MOVABLE, NULL);
	return cma_alloc(cma, count, align, GFP_KERNEL);
}

bool zmc_cma_release(struct cma *cma, struct page *pages, int count)
{
	if (!zmc_reserved_mem_inited)
		return cma_release(cma, pages, count);

	return cma_release(cma, pages, count);
}
