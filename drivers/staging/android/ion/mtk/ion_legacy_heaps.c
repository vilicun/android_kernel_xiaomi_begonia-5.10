// SPDX-License-Identifier: GPL-2.0
/*
 * The MediaTek ION heaps of 4.14, as heaps of the 5.10 ION core, with their
 * 4.14 heap ids:
 *
 *   2		carveout, the "mediatek,ion-carveout-heap" reserved memory
 *   10, 12	multimedia and camera: pages, mapped through M4U on demand
 *   14, 15	VA and PA to M4U address: no memory of their own, see ion_legacy.c
 *   13, 16..22	secure memory from the trusted memory subsystem
 */
#include <linux/dma-buf.h>
#include <linux/err.h>
#include <linux/genalloc.h>
#include <linux/highmem.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/ion.h>
#include <linux/mm.h>
#include <linux/of_reserved_mem.h>
#include <linux/sched/signal.h>
#include <linux/slab.h>
#include <linux/workqueue.h>

#include "m4u.h"
#include "mtk_ion.h"
#ifdef CONFIG_MTK_TRUSTED_MEMORY_SUBSYSTEM
#include "trusted_mem_api.h"
#endif
#include "ion_legacy.h"

#define MTK_ION_FLAG_INIT_ZERO	BIT(16)	/* ION_FLAG_MM_HEAP_INIT_ZERO */
#define MTK_ION_CARVEOUT_ID	2

void mtk_ion_info_init(struct mtk_ion_info *info)
{
	int i;

	mutex_init(&info->lock);
	info->module_id = -1;
	info->fix_module_id = -1;
	for (i = 0; i < MTK_ION_DOMAINS; i++) {
		info->port[i] = -1;
		info->fix_port[i] = -1;
	}
	strscpy(info->dbg_name, "nothing", sizeof(info->dbg_name));
}

/* M4U frees the tables it created itself; others stay with their owner */
void mtk_ion_info_unmap(struct mtk_ion_info *info, size_t size)
{
	int i;

	for (i = 0; i < MTK_ION_DOMAINS; i++) {
		if (info->mva[i])
			m4u_dealloc_mva_sg(info->port[i], NULL, size,
					   info->mva[i]);
		if (info->fix_mva[i])
			m4u_dealloc_mva_sg(info->fix_port[i], NULL, size,
					   info->fix_mva[i]);
		info->mva[i] = 0;
		info->fix_mva[i] = 0;
	}
}

/* ------------------------------------------------------------------ pool */

/*
 * ION_MM_ACQ_CACHE_POOL asks for pages to be set aside for the camera;
 * allocations from the camera heap take them first and the shrinker of that
 * heap gives back what is left.
 */
#define POOL_ORDER	4

static LIST_HEAD(mtk_pool);
static DEFINE_SPINLOCK(mtk_pool_lock);
static unsigned long mtk_pool_chunks;
static unsigned long mtk_pool_target;

static struct page *mtk_pool_get(void)
{
	struct page *page;

	spin_lock(&mtk_pool_lock);
	page = list_first_entry_or_null(&mtk_pool, struct page, lru);
	if (page) {
		list_del(&page->lru);
		mtk_pool_chunks--;
	}
	spin_unlock(&mtk_pool_lock);
	return page;
}

static void mtk_pool_fill(struct work_struct *work)
{
	while (READ_ONCE(mtk_pool_chunks) < READ_ONCE(mtk_pool_target)) {
		struct page *page = alloc_pages((GFP_HIGHUSER | __GFP_ZERO |
						 __GFP_NOWARN | __GFP_NORETRY),
						POOL_ORDER);

		if (!page)
			break;
		spin_lock(&mtk_pool_lock);
		list_add(&page->lru, &mtk_pool);
		mtk_pool_chunks++;
		spin_unlock(&mtk_pool_lock);
		cond_resched();
	}
}

static DECLARE_WORK(mtk_pool_work, mtk_pool_fill);

void mtk_ion_pool_acquire(size_t len)
{
	if (!len || len >= MTK_ION_MAX_ALLOC ||
	    len >> PAGE_SHIFT > totalram_pages() / 4)
		return;

	WRITE_ONCE(mtk_pool_target,
		   DIV_ROUND_UP(len, PAGE_SIZE << POOL_ORDER));
	schedule_work(&mtk_pool_work);
}

size_t mtk_ion_pool_bytes(void)
{
	return READ_ONCE(mtk_pool_chunks) * (PAGE_SIZE << POOL_ORDER);
}

static int mtk_pool_shrink(struct ion_heap *heap, gfp_t gfp_mask,
			   int nr_to_scan)
{
	int freed = 0;

	if (!nr_to_scan)
		return READ_ONCE(mtk_pool_chunks) << POOL_ORDER;

	WRITE_ONCE(mtk_pool_target, 0);
	while (freed < nr_to_scan) {
		struct page *page = mtk_pool_get();

		if (!page)
			break;
		__free_pages(page, POOL_ORDER);
		freed += 1 << POOL_ORDER;
	}
	return freed;
}

static long mtk_pool_pages(struct ion_heap *heap)
{
	return READ_ONCE(mtk_pool_chunks) << POOL_ORDER;
}

/* --------------------------------------------- multimedia heaps (pages) */

static const unsigned int mtk_orders[] = { 8, 4, 0 };

static struct page *mtk_alloc_chunk(struct ion_heap *heap, unsigned long size,
				    unsigned int max_order)
{
	struct page *page;
	int i;

	for (i = 0; i < ARRAY_SIZE(mtk_orders); i++) {
		unsigned int order = mtk_orders[i];
		gfp_t gfp = GFP_HIGHUSER | __GFP_ZERO;

		if (size < (PAGE_SIZE << order) || order > max_order)
			continue;

		page = NULL;
		if (order == POOL_ORDER &&
		    heap->id == ION_HEAP_TYPE_MULTIMEDIA_FOR_CAMERA)
			page = mtk_pool_get();
		if (!page) {
			if (order)
				gfp = (gfp | __GFP_NOWARN | __GFP_NORETRY) &
				      ~__GFP_RECLAIM;
			page = alloc_pages(gfp, order);
		}
		if (!page)
			continue;

		set_page_private(page, order);
		return page;
	}
	return NULL;
}

static int mtk_mm_allocate(struct ion_heap *heap, struct ion_buffer *buffer,
			   unsigned long len, unsigned long flags)
{
	unsigned int max_order = mtk_orders[0];
	unsigned long remaining = len;
	struct page *page, *tmp;
	struct mtk_ion_info *info;
	struct scatterlist *sg;
	struct sg_table *table;
	unsigned int nents = 0;
	LIST_HEAD(pages);
	int ret = -ENOMEM;

	if (len > MTK_ION_MAX_ALLOC)
		return -EINVAL;
	if (len >> PAGE_SHIFT > totalram_pages() / 2)
		return -ENOMEM;

	while (remaining) {
		if (fatal_signal_pending(current)) {
			ret = -EINTR;
			goto free_pages;
		}
		page = mtk_alloc_chunk(heap, remaining, max_order);
		if (!page)
			goto free_pages;
		list_add_tail(&page->lru, &pages);
		max_order = page_private(page);
		remaining -= PAGE_SIZE << max_order;
		nents++;
	}

	info = kzalloc(sizeof(*info), GFP_KERNEL);
	table = kzalloc(sizeof(*table), GFP_KERNEL);
	if (!info || !table || sg_alloc_table(table, nents, GFP_KERNEL))
		goto free_info;

	sg = table->sgl;
	list_for_each_entry_safe(page, tmp, &pages, lru) {
		list_del(&page->lru);
		sg_set_page(sg, page, PAGE_SIZE << page_private(page), 0);
		sg_dma_len(sg) = sg->length;
		set_page_private(page, 0);
		sg = sg_next(sg);
	}

	mtk_ion_info_init(info);
	buffer->priv_virt = info;
	buffer->sg_table = table;
	/* the zeroes must reach memory before an uncached or device access */
	ion_buffer_prep_noncached(buffer);
	return 0;

free_info:
	kfree(table);
	kfree(info);
free_pages:
	list_for_each_entry_safe(page, tmp, &pages, lru) {
		unsigned int order = page_private(page);

		list_del(&page->lru);
		set_page_private(page, 0);
		__free_pages(page, order);
	}
	return ret;
}

static void mtk_mm_free(struct ion_buffer *buffer)
{
	struct mtk_ion_info *info = buffer->priv_virt;
	struct sg_table *table = buffer->sg_table;
	struct scatterlist *sg;
	int i;

	mtk_ion_info_unmap(info, buffer->size);
	kfree(info);

	for_each_sg(table->sgl, sg, table->orig_nents, i)
		__free_pages(sg_page(sg), get_order(sg->length));
	sg_free_table(table);
	kfree(table);
}

static struct ion_heap_ops mtk_mm_ops = {
	.allocate = mtk_mm_allocate,
	.free = mtk_mm_free,
};

static struct ion_heap_ops mtk_camera_ops = {
	.allocate = mtk_mm_allocate,
	.free = mtk_mm_free,
	.shrink = mtk_pool_shrink,
	.get_pool_size = mtk_pool_pages,
};

/* the VA/PA to M4U heaps only exist through the handle API */
static int mtk_map_allocate(struct ion_heap *heap, struct ion_buffer *buffer,
			    unsigned long len, unsigned long flags)
{
	return -EINVAL;
}

static void mtk_map_free(struct ion_buffer *buffer)
{
}

static struct ion_heap_ops mtk_map_ops = {
	.allocate = mtk_map_allocate,
	.free = mtk_map_free,
};

/* ------------------------------ dma-buf of memory without struct pages */

static int mtk_nopage_attach(struct dma_buf *dmabuf,
			     struct dma_buf_attachment *attachment)
{
	return 0;
}

static void mtk_nopage_detach(struct dma_buf *dmabuf,
			      struct dma_buf_attachment *attachment)
{
}

static struct sg_table *mtk_nopage_table(dma_addr_t addr, size_t size)
{
	struct sg_table *table;

	table = kzalloc(sizeof(*table), GFP_KERNEL);
	if (!table)
		return ERR_PTR(-ENOMEM);
	if (sg_alloc_table(table, 1, GFP_KERNEL)) {
		kfree(table);
		return ERR_PTR(-ENOMEM);
	}
	sg_set_page(table->sgl, NULL, size, 0);
	sg_dma_address(table->sgl) = addr;
	sg_dma_len(table->sgl) = size;
	return table;
}

static void mtk_nopage_unmap(struct dma_buf_attachment *attachment,
			     struct sg_table *table,
			     enum dma_data_direction direction)
{
	sg_free_table(table);
	kfree(table);
}

static int mtk_nopage_cpu_access(struct dma_buf *dmabuf,
				 enum dma_data_direction direction)
{
	return 0;
}

/* ---------------------------------------------------------- secure heaps */

#ifdef CONFIG_MTK_TRUSTED_MEMORY_SUBSYSTEM
struct mtk_sec_buffer {
	struct mtk_ion_info info;	/* first, see mtk_ion_buffer_info() */
	u32 sec_handle;
};

static enum TRUSTED_MEM_REQ_TYPE mtk_sec_type(unsigned int heap_id)
{
	switch (heap_id) {
	case ION_HEAP_TYPE_MULTIMEDIA_PROT:
		return TRUSTED_MEM_REQ_PROT;
	case ION_HEAP_TYPE_MULTIMEDIA_2D_FR:
		return TRUSTED_MEM_REQ_2D_FR;
	case ION_HEAP_TYPE_MULTIMEDIA_WFD:
		return TRUSTED_MEM_REQ_WFD;
	case ION_HEAP_TYPE_MULTIMEDIA_HAPP:
		return TRUSTED_MEM_REQ_HAPP;
	case ION_HEAP_TYPE_MULTIMEDIA_HAPP_EXTRA:
		return TRUSTED_MEM_REQ_HAPP_EXTRA;
	case ION_HEAP_TYPE_MULTIMEDIA_SDSP:
		return TRUSTED_MEM_REQ_SDSP;
	case ION_HEAP_TYPE_MULTIMEDIA_SDSP_SHARED:
		return TRUSTED_MEM_REQ_SDSP_SHARED;
	default:
		return TRUSTED_MEM_REQ_SVP;
	}
}

static int mtk_sec_allocate(struct ion_heap *heap, struct ion_buffer *buffer,
			    unsigned long len, unsigned long flags)
{
	struct mtk_sec_buffer *sec;
	struct sg_table *table;
	u32 refcount = 0;
	int ret;

	if (len > MTK_ION_MAX_ALLOC)
		return -EINVAL;

	sec = kzalloc(sizeof(*sec), GFP_KERNEL);
	if (!sec)
		return -ENOMEM;
	mtk_ion_info_init(&sec->info);

	/* alignment 0: the subsystem picks the one the size needs */
	if (flags & MTK_ION_FLAG_INIT_ZERO)
		ret = trusted_mem_api_alloc_zero(mtk_sec_type(heap->id), 0,
						 len, &refcount,
						 &sec->sec_handle,
						 (u8 *)heap->name, heap->id);
	else
		ret = trusted_mem_api_alloc(mtk_sec_type(heap->id), 0, len,
					    &refcount, &sec->sec_handle,
					    (u8 *)heap->name, heap->id);
	if (ret || !sec->sec_handle) {
		kfree(sec);
		return -ENOMEM;
	}

	table = mtk_nopage_table(sec->sec_handle, len);
	if (IS_ERR(table)) {
		trusted_mem_api_unref(mtk_sec_type(heap->id), sec->sec_handle,
				      (u8 *)heap->name, heap->id);
		kfree(sec);
		return PTR_ERR(table);
	}

	buffer->flags &= ~ION_FLAG_CACHED;
	buffer->priv_virt = sec;
	buffer->sg_table = table;
	return 0;
}

static void mtk_sec_free(struct ion_buffer *buffer)
{
	struct mtk_sec_buffer *sec = buffer->priv_virt;
	struct ion_heap *heap = buffer->heap;

	trusted_mem_api_unref(mtk_sec_type(heap->id), sec->sec_handle,
			      (u8 *)heap->name, heap->id);
	sg_free_table(buffer->sg_table);
	kfree(buffer->sg_table);
	kfree(sec);
}

/* as in 4.14, the address a secure buffer is known by is its handle */
static struct sg_table *mtk_sec_map(struct dma_buf_attachment *attachment,
				    enum dma_data_direction direction)
{
	struct ion_buffer *buffer = attachment->dmabuf->priv;
	struct mtk_sec_buffer *sec = buffer->priv_virt;

	return mtk_nopage_table(sec->sec_handle, buffer->size);
}

/* secure memory is never visible to the CPU */
static int mtk_sec_mmap(struct dma_buf *dmabuf, struct vm_area_struct *vma)
{
	return -EPERM;
}

static void *mtk_sec_vmap(struct dma_buf *dmabuf)
{
	return NULL;
}

static void mtk_sec_vunmap(struct dma_buf *dmabuf, void *vaddr)
{
}

static struct ion_heap_ops mtk_sec_ops = {
	.allocate = mtk_sec_allocate,
	.free = mtk_sec_free,
};
#endif

/* -------------------------------------------------------------- carveout */

static phys_addr_t mtk_carveout_base;
static phys_addr_t mtk_carveout_size;
static struct gen_pool *mtk_carveout_pool;

static int __init mtk_carveout_reserve(struct reserved_mem *mem)
{
	mtk_carveout_base = mem->base;
	mtk_carveout_size = mem->size;
	return 0;
}
RESERVEDMEM_OF_DECLARE(mtk_ion_carveout, "mediatek,ion-carveout-heap",
		       mtk_carveout_reserve);

static phys_addr_t mtk_carveout_addr(struct ion_buffer *buffer)
{
	return *(phys_addr_t *)buffer->priv_virt;
}

static int mtk_carveout_allocate(struct ion_heap *heap,
				 struct ion_buffer *buffer,
				 unsigned long len, unsigned long flags)
{
	struct sg_table *table;
	void __iomem *va;
	phys_addr_t *pa;

	pa = kzalloc(sizeof(*pa), GFP_KERNEL);
	if (!pa)
		return -ENOMEM;

	*pa = gen_pool_alloc(mtk_carveout_pool, len);
	if (!*pa)
		goto free_pa;

	va = ioremap_wc(*pa, len);
	if (!va)
		goto free_region;
	memset_io(va, 0, len);
	iounmap(va);

	table = mtk_nopage_table(*pa, len);
	if (IS_ERR(table))
		goto free_region;

	buffer->priv_virt = pa;
	buffer->sg_table = table;
	return 0;

free_region:
	gen_pool_free(mtk_carveout_pool, *pa, len);
free_pa:
	kfree(pa);
	return -ENOMEM;
}

static void mtk_carveout_free(struct ion_buffer *buffer)
{
	gen_pool_free(mtk_carveout_pool, mtk_carveout_addr(buffer),
		      buffer->size);
	sg_free_table(buffer->sg_table);
	kfree(buffer->sg_table);
	kfree(buffer->priv_virt);
}

static struct sg_table *mtk_carveout_map(struct dma_buf_attachment *attachment,
					 enum dma_data_direction direction)
{
	struct ion_buffer *buffer = attachment->dmabuf->priv;

	return mtk_nopage_table(mtk_carveout_addr(buffer), buffer->size);
}

static int mtk_carveout_mmap(struct dma_buf *dmabuf,
			     struct vm_area_struct *vma)
{
	struct ion_buffer *buffer = dmabuf->priv;

	vma->vm_page_prot = pgprot_writecombine(vma->vm_page_prot);
	return vm_iomap_memory(vma, mtk_carveout_addr(buffer), buffer->size);
}

static void *mtk_carveout_vmap(struct dma_buf *dmabuf)
{
	struct ion_buffer *buffer = dmabuf->priv;

	return (void __force *)ioremap_wc(mtk_carveout_addr(buffer),
					  buffer->size);
}

static void mtk_carveout_vunmap(struct dma_buf *dmabuf, void *vaddr)
{
	iounmap((void __iomem *)vaddr);
}

static struct ion_heap_ops mtk_carveout_ops = {
	.allocate = mtk_carveout_allocate,
	.free = mtk_carveout_free,
};

/* ------------------------------------------------------------- accessors */

struct mtk_ion_info *mtk_ion_buffer_info(struct ion_buffer *buffer)
{
	const struct ion_heap_ops *ops = buffer->heap->ops;

	if (ops == &mtk_mm_ops || ops == &mtk_camera_ops)
		return buffer->priv_virt;
#ifdef CONFIG_MTK_TRUSTED_MEMORY_SUBSYSTEM
	if (ops == &mtk_sec_ops)
		return buffer->priv_virt;
#endif
	return NULL;
}

bool mtk_ion_buffer_secure(struct ion_buffer *buffer, u32 *sec_handle)
{
#ifdef CONFIG_MTK_TRUSTED_MEMORY_SUBSYSTEM
	if (buffer->heap->ops == &mtk_sec_ops) {
		struct mtk_sec_buffer *sec = buffer->priv_virt;

		if (sec_handle)
			*sec_handle = sec->sec_handle;
		return true;
	}
#endif
	return false;
}

bool mtk_ion_buffer_carveout(struct ion_buffer *buffer, phys_addr_t *pa)
{
	if (buffer->heap->ops != &mtk_carveout_ops)
		return false;
	if (pa)
		*pa = mtk_carveout_addr(buffer);
	return true;
}

/* ---------------------------------------------------------- registration */

static int __init mtk_add_heap(unsigned int id, const char *name,
			       struct ion_heap_ops *ops)
{
	struct ion_heap *heap;
	int ret;

	heap = kzalloc(sizeof(*heap), GFP_KERNEL);
	if (!heap)
		return -ENOMEM;

	heap->ops = ops;
	heap->name = name;
	/* the core takes the wanted id as a bit */
	heap->id = BIT(id);
	heap->type = id == MTK_ION_CARVEOUT_ID ? ION_HEAP_TYPE_DMA :
						 ION_HEAP_TYPE_CUSTOM;

#ifdef CONFIG_MTK_TRUSTED_MEMORY_SUBSYSTEM
	if (ops == &mtk_sec_ops) {
		heap->buf_ops.attach = mtk_nopage_attach;
		heap->buf_ops.detach = mtk_nopage_detach;
		heap->buf_ops.map_dma_buf = mtk_sec_map;
		heap->buf_ops.unmap_dma_buf = mtk_nopage_unmap;
		heap->buf_ops.mmap = mtk_sec_mmap;
		heap->buf_ops.vmap = mtk_sec_vmap;
		heap->buf_ops.vunmap = mtk_sec_vunmap;
		heap->buf_ops.begin_cpu_access = mtk_nopage_cpu_access;
		heap->buf_ops.end_cpu_access = mtk_nopage_cpu_access;
	}
#endif
	if (ops == &mtk_carveout_ops) {
		heap->buf_ops.attach = mtk_nopage_attach;
		heap->buf_ops.detach = mtk_nopage_detach;
		heap->buf_ops.map_dma_buf = mtk_carveout_map;
		heap->buf_ops.unmap_dma_buf = mtk_nopage_unmap;
		heap->buf_ops.mmap = mtk_carveout_mmap;
		heap->buf_ops.vmap = mtk_carveout_vmap;
		heap->buf_ops.vunmap = mtk_carveout_vunmap;
		heap->buf_ops.begin_cpu_access = mtk_nopage_cpu_access;
		heap->buf_ops.end_cpu_access = mtk_nopage_cpu_access;
	}

	ret = ion_device_add_heap(heap);
	if (ret) {
		pr_err("mtk_ion: cannot add heap %s: %d\n", name, ret);
		kfree(heap);
	}
	return ret;
}

/* after the ION device, which is a subsys_initcall */
static int __init mtk_ion_heaps_init(void)
{
	mtk_add_heap(ION_HEAP_TYPE_MULTIMEDIA, "ion_mm_heap", &mtk_mm_ops);
	mtk_add_heap(ION_HEAP_TYPE_MULTIMEDIA_FOR_CAMERA,
		     "ion_mm_heap_for_camera", &mtk_camera_ops);
	mtk_add_heap(ION_HEAP_TYPE_MULTIMEDIA_MAP_MVA,
		     "ion_mm_heap_for_va2mva", &mtk_map_ops);
	mtk_add_heap(ION_HEAP_TYPE_MULTIMEDIA_PA2MVA,
		     "ion_mm_heap_for_pa2mva", &mtk_map_ops);

#ifdef CONFIG_MTK_TRUSTED_MEMORY_SUBSYSTEM
	mtk_add_heap(ION_HEAP_TYPE_MULTIMEDIA_SEC, "ion_sec_heap",
		     &mtk_sec_ops);
	mtk_add_heap(ION_HEAP_TYPE_MULTIMEDIA_PROT, "ion_sec_heap_protected",
		     &mtk_sec_ops);
	mtk_add_heap(ION_HEAP_TYPE_MULTIMEDIA_2D_FR, "ion_sec_heap_2d_fr",
		     &mtk_sec_ops);
	mtk_add_heap(ION_HEAP_TYPE_MULTIMEDIA_WFD, "ion_sec_heap_wfd",
		     &mtk_sec_ops);
	mtk_add_heap(ION_HEAP_TYPE_MULTIMEDIA_HAPP, "ion_sec_heap_happ",
		     &mtk_sec_ops);
	mtk_add_heap(ION_HEAP_TYPE_MULTIMEDIA_HAPP_EXTRA,
		     "ion_sec_heap_happ_mem", &mtk_sec_ops);
	mtk_add_heap(ION_HEAP_TYPE_MULTIMEDIA_SDSP, "ion_sec_heap_sdsp",
		     &mtk_sec_ops);
	mtk_add_heap(ION_HEAP_TYPE_MULTIMEDIA_SDSP_SHARED,
		     "ion_sec_heap_sdsp_shared", &mtk_sec_ops);
#endif

	if (mtk_carveout_base && mtk_carveout_size) {
		mtk_carveout_pool = gen_pool_create(PAGE_SHIFT, -1);
		if (!mtk_carveout_pool)
			return -ENOMEM;
		if (gen_pool_add(mtk_carveout_pool, mtk_carveout_base,
				 mtk_carveout_size, -1)) {
			gen_pool_destroy(mtk_carveout_pool);
			return -ENOMEM;
		}
		mtk_add_heap(MTK_ION_CARVEOUT_ID, "ion_carveout_heap",
			     &mtk_carveout_ops);
	}
	return 0;
}
subsys_initcall_sync(mtk_ion_heaps_init);
