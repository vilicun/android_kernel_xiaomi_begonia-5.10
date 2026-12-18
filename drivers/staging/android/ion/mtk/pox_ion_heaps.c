// SPDX-License-Identifier: GPL-2.0
/*
 * The MediaTek ION heaps of 4.14, as heaps of the 5.10 ION core, with their
 * 4.14 heap ids:
 *
 *   2		carveout, the "mediatek,ion-carveout-heap" reserved memory
 *   10, 12	multimedia and camera: pages, mapped through M4U on demand
 *   14, 15	VA and PA to M4U address: no memory of their own, see pox_ion.c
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
#include "pox_ion.h"

#define POX_ION_FLAG_INIT_ZERO	BIT(16)	/* ION_FLAG_MM_HEAP_INIT_ZERO */
#define POX_ION_CARVEOUT_ID	2

void pox_ion_info_init(struct pox_ion_info *info)
{
	int i;

	mutex_init(&info->lock);
	info->module_id = -1;
	info->fix_module_id = -1;
	for (i = 0; i < POX_ION_DOMAINS; i++) {
		info->port[i] = -1;
		info->fix_port[i] = -1;
	}
	strscpy(info->dbg_name, "nothing", sizeof(info->dbg_name));
}

/* M4U frees the tables it created itself; others stay with their owner */
void pox_ion_info_unmap(struct pox_ion_info *info, size_t size)
{
	int i;

	for (i = 0; i < POX_ION_DOMAINS; i++) {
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

static LIST_HEAD(pox_pool);
static DEFINE_SPINLOCK(pox_pool_lock);
static unsigned long pox_pool_chunks;
static unsigned long pox_pool_target;

static struct page *pox_pool_get(void)
{
	struct page *page;

	spin_lock(&pox_pool_lock);
	page = list_first_entry_or_null(&pox_pool, struct page, lru);
	if (page) {
		list_del(&page->lru);
		pox_pool_chunks--;
	}
	spin_unlock(&pox_pool_lock);
	return page;
}

static void pox_pool_fill(struct work_struct *work)
{
	while (READ_ONCE(pox_pool_chunks) < READ_ONCE(pox_pool_target)) {
		struct page *page = alloc_pages((GFP_HIGHUSER | __GFP_ZERO |
						 __GFP_NOWARN | __GFP_NORETRY),
						POOL_ORDER);

		if (!page)
			break;
		spin_lock(&pox_pool_lock);
		list_add(&page->lru, &pox_pool);
		pox_pool_chunks++;
		spin_unlock(&pox_pool_lock);
		cond_resched();
	}
}

static DECLARE_WORK(pox_pool_work, pox_pool_fill);

void pox_ion_pool_acquire(size_t len)
{
	if (!len || len >= POX_ION_MAX_ALLOC ||
	    len >> PAGE_SHIFT > totalram_pages() / 4)
		return;

	WRITE_ONCE(pox_pool_target,
		   DIV_ROUND_UP(len, PAGE_SIZE << POOL_ORDER));
	schedule_work(&pox_pool_work);
}

size_t pox_ion_pool_bytes(void)
{
	return READ_ONCE(pox_pool_chunks) * (PAGE_SIZE << POOL_ORDER);
}

static int pox_pool_shrink(struct ion_heap *heap, gfp_t gfp_mask,
			   int nr_to_scan)
{
	int freed = 0;

	if (!nr_to_scan)
		return READ_ONCE(pox_pool_chunks) << POOL_ORDER;

	WRITE_ONCE(pox_pool_target, 0);
	while (freed < nr_to_scan) {
		struct page *page = pox_pool_get();

		if (!page)
			break;
		__free_pages(page, POOL_ORDER);
		freed += 1 << POOL_ORDER;
	}
	return freed;
}

static long pox_pool_pages(struct ion_heap *heap)
{
	return READ_ONCE(pox_pool_chunks) << POOL_ORDER;
}

/* --------------------------------------------- multimedia heaps (pages) */

static const unsigned int pox_orders[] = { 8, 4, 0 };

static struct page *pox_alloc_chunk(struct ion_heap *heap, unsigned long size,
				    unsigned int max_order)
{
	struct page *page;
	int i;

	for (i = 0; i < ARRAY_SIZE(pox_orders); i++) {
		unsigned int order = pox_orders[i];
		gfp_t gfp = GFP_HIGHUSER | __GFP_ZERO;

		if (size < (PAGE_SIZE << order) || order > max_order)
			continue;

		page = NULL;
		if (order == POOL_ORDER &&
		    heap->id == ION_HEAP_TYPE_MULTIMEDIA_FOR_CAMERA)
			page = pox_pool_get();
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

static int pox_mm_allocate(struct ion_heap *heap, struct ion_buffer *buffer,
			   unsigned long len, unsigned long flags)
{
	unsigned int max_order = pox_orders[0];
	unsigned long remaining = len;
	struct page *page, *tmp;
	struct pox_ion_info *info;
	struct scatterlist *sg;
	struct sg_table *table;
	unsigned int nents = 0;
	LIST_HEAD(pages);
	int ret = -ENOMEM;

	if (len > POX_ION_MAX_ALLOC)
		return -EINVAL;
	if (len >> PAGE_SHIFT > totalram_pages() / 2)
		return -ENOMEM;

	while (remaining) {
		if (fatal_signal_pending(current)) {
			ret = -EINTR;
			goto free_pages;
		}
		page = pox_alloc_chunk(heap, remaining, max_order);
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

	pox_ion_info_init(info);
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

static void pox_mm_free(struct ion_buffer *buffer)
{
	struct pox_ion_info *info = buffer->priv_virt;
	struct sg_table *table = buffer->sg_table;
	struct scatterlist *sg;
	int i;

	pox_ion_info_unmap(info, buffer->size);
	kfree(info);

	for_each_sg(table->sgl, sg, table->orig_nents, i)
		__free_pages(sg_page(sg), get_order(sg->length));
	sg_free_table(table);
	kfree(table);
}

static struct ion_heap_ops pox_mm_ops = {
	.allocate = pox_mm_allocate,
	.free = pox_mm_free,
};

static struct ion_heap_ops pox_camera_ops = {
	.allocate = pox_mm_allocate,
	.free = pox_mm_free,
	.shrink = pox_pool_shrink,
	.get_pool_size = pox_pool_pages,
};

/* the VA/PA to M4U heaps only exist through the handle API */
static int pox_map_allocate(struct ion_heap *heap, struct ion_buffer *buffer,
			    unsigned long len, unsigned long flags)
{
	return -EINVAL;
}

static void pox_map_free(struct ion_buffer *buffer)
{
}

static struct ion_heap_ops pox_map_ops = {
	.allocate = pox_map_allocate,
	.free = pox_map_free,
};

/* ------------------------------ dma-buf of memory without struct pages */

static int pox_nopage_attach(struct dma_buf *dmabuf,
			     struct dma_buf_attachment *attachment)
{
	return 0;
}

static void pox_nopage_detach(struct dma_buf *dmabuf,
			      struct dma_buf_attachment *attachment)
{
}

static struct sg_table *pox_nopage_table(dma_addr_t addr, size_t size)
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

static void pox_nopage_unmap(struct dma_buf_attachment *attachment,
			     struct sg_table *table,
			     enum dma_data_direction direction)
{
	sg_free_table(table);
	kfree(table);
}

static int pox_nopage_cpu_access(struct dma_buf *dmabuf,
				 enum dma_data_direction direction)
{
	return 0;
}

/* ---------------------------------------------------------- secure heaps */

#ifdef CONFIG_MTK_TRUSTED_MEMORY_SUBSYSTEM
struct pox_sec_buffer {
	struct pox_ion_info info;	/* first, see pox_ion_buffer_info() */
	u32 sec_handle;
};

static enum TRUSTED_MEM_REQ_TYPE pox_sec_type(unsigned int heap_id)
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

static int pox_sec_allocate(struct ion_heap *heap, struct ion_buffer *buffer,
			    unsigned long len, unsigned long flags)
{
	struct pox_sec_buffer *sec;
	struct sg_table *table;
	u32 refcount = 0;
	int ret;

	if (len > POX_ION_MAX_ALLOC)
		return -EINVAL;

	sec = kzalloc(sizeof(*sec), GFP_KERNEL);
	if (!sec)
		return -ENOMEM;
	pox_ion_info_init(&sec->info);

	/* alignment 0: the subsystem picks the one the size needs */
	if (flags & POX_ION_FLAG_INIT_ZERO)
		ret = trusted_mem_api_alloc_zero(pox_sec_type(heap->id), 0,
						 len, &refcount,
						 &sec->sec_handle,
						 (u8 *)heap->name, heap->id);
	else
		ret = trusted_mem_api_alloc(pox_sec_type(heap->id), 0, len,
					    &refcount, &sec->sec_handle,
					    (u8 *)heap->name, heap->id);
	if (ret || !sec->sec_handle) {
		kfree(sec);
		return -ENOMEM;
	}

	table = pox_nopage_table(sec->sec_handle, len);
	if (IS_ERR(table)) {
		trusted_mem_api_unref(pox_sec_type(heap->id), sec->sec_handle,
				      (u8 *)heap->name, heap->id);
		kfree(sec);
		return PTR_ERR(table);
	}

	buffer->flags &= ~ION_FLAG_CACHED;
	buffer->priv_virt = sec;
	buffer->sg_table = table;
	return 0;
}

static void pox_sec_free(struct ion_buffer *buffer)
{
	struct pox_sec_buffer *sec = buffer->priv_virt;
	struct ion_heap *heap = buffer->heap;

	trusted_mem_api_unref(pox_sec_type(heap->id), sec->sec_handle,
			      (u8 *)heap->name, heap->id);
	sg_free_table(buffer->sg_table);
	kfree(buffer->sg_table);
	kfree(sec);
}

/* as in 4.14, the address a secure buffer is known by is its handle */
static struct sg_table *pox_sec_map(struct dma_buf_attachment *attachment,
				    enum dma_data_direction direction)
{
	struct ion_buffer *buffer = attachment->dmabuf->priv;
	struct pox_sec_buffer *sec = buffer->priv_virt;

	return pox_nopage_table(sec->sec_handle, buffer->size);
}

/* secure memory is never visible to the CPU */
static int pox_sec_mmap(struct dma_buf *dmabuf, struct vm_area_struct *vma)
{
	return -EPERM;
}

static void *pox_sec_vmap(struct dma_buf *dmabuf)
{
	return NULL;
}

static void pox_sec_vunmap(struct dma_buf *dmabuf, void *vaddr)
{
}

static struct ion_heap_ops pox_sec_ops = {
	.allocate = pox_sec_allocate,
	.free = pox_sec_free,
};
#endif

/* -------------------------------------------------------------- carveout */

static phys_addr_t pox_carveout_base;
static phys_addr_t pox_carveout_size;
static struct gen_pool *pox_carveout_pool;

static int __init pox_carveout_reserve(struct reserved_mem *mem)
{
	pox_carveout_base = mem->base;
	pox_carveout_size = mem->size;
	return 0;
}
RESERVEDMEM_OF_DECLARE(pox_ion_carveout, "mediatek,ion-carveout-heap",
		       pox_carveout_reserve);

static phys_addr_t pox_carveout_addr(struct ion_buffer *buffer)
{
	return *(phys_addr_t *)buffer->priv_virt;
}

static int pox_carveout_allocate(struct ion_heap *heap,
				 struct ion_buffer *buffer,
				 unsigned long len, unsigned long flags)
{
	struct sg_table *table;
	void __iomem *va;
	phys_addr_t *pa;

	pa = kzalloc(sizeof(*pa), GFP_KERNEL);
	if (!pa)
		return -ENOMEM;

	*pa = gen_pool_alloc(pox_carveout_pool, len);
	if (!*pa)
		goto free_pa;

	va = ioremap_wc(*pa, len);
	if (!va)
		goto free_region;
	memset_io(va, 0, len);
	iounmap(va);

	table = pox_nopage_table(*pa, len);
	if (IS_ERR(table))
		goto free_region;

	buffer->priv_virt = pa;
	buffer->sg_table = table;
	return 0;

free_region:
	gen_pool_free(pox_carveout_pool, *pa, len);
free_pa:
	kfree(pa);
	return -ENOMEM;
}

static void pox_carveout_free(struct ion_buffer *buffer)
{
	gen_pool_free(pox_carveout_pool, pox_carveout_addr(buffer),
		      buffer->size);
	sg_free_table(buffer->sg_table);
	kfree(buffer->sg_table);
	kfree(buffer->priv_virt);
}

static struct sg_table *pox_carveout_map(struct dma_buf_attachment *attachment,
					 enum dma_data_direction direction)
{
	struct ion_buffer *buffer = attachment->dmabuf->priv;

	return pox_nopage_table(pox_carveout_addr(buffer), buffer->size);
}

static int pox_carveout_mmap(struct dma_buf *dmabuf,
			     struct vm_area_struct *vma)
{
	struct ion_buffer *buffer = dmabuf->priv;

	vma->vm_page_prot = pgprot_writecombine(vma->vm_page_prot);
	return vm_iomap_memory(vma, pox_carveout_addr(buffer), buffer->size);
}

static void *pox_carveout_vmap(struct dma_buf *dmabuf)
{
	struct ion_buffer *buffer = dmabuf->priv;

	return (void __force *)ioremap_wc(pox_carveout_addr(buffer),
					  buffer->size);
}

static void pox_carveout_vunmap(struct dma_buf *dmabuf, void *vaddr)
{
	iounmap((void __iomem *)vaddr);
}

static struct ion_heap_ops pox_carveout_ops = {
	.allocate = pox_carveout_allocate,
	.free = pox_carveout_free,
};

/* ------------------------------------------------------------- accessors */

struct pox_ion_info *pox_ion_buffer_info(struct ion_buffer *buffer)
{
	const struct ion_heap_ops *ops = buffer->heap->ops;

	if (ops == &pox_mm_ops || ops == &pox_camera_ops)
		return buffer->priv_virt;
#ifdef CONFIG_MTK_TRUSTED_MEMORY_SUBSYSTEM
	if (ops == &pox_sec_ops)
		return buffer->priv_virt;
#endif
	return NULL;
}

bool pox_ion_buffer_secure(struct ion_buffer *buffer, u32 *sec_handle)
{
#ifdef CONFIG_MTK_TRUSTED_MEMORY_SUBSYSTEM
	if (buffer->heap->ops == &pox_sec_ops) {
		struct pox_sec_buffer *sec = buffer->priv_virt;

		if (sec_handle)
			*sec_handle = sec->sec_handle;
		return true;
	}
#endif
	return false;
}

bool pox_ion_buffer_carveout(struct ion_buffer *buffer, phys_addr_t *pa)
{
	if (buffer->heap->ops != &pox_carveout_ops)
		return false;
	if (pa)
		*pa = pox_carveout_addr(buffer);
	return true;
}

/* ---------------------------------------------------------- registration */

static int __init pox_add_heap(unsigned int id, const char *name,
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
	heap->type = id == POX_ION_CARVEOUT_ID ? ION_HEAP_TYPE_DMA :
						 ION_HEAP_TYPE_CUSTOM;

#ifdef CONFIG_MTK_TRUSTED_MEMORY_SUBSYSTEM
	if (ops == &pox_sec_ops) {
		heap->buf_ops.attach = pox_nopage_attach;
		heap->buf_ops.detach = pox_nopage_detach;
		heap->buf_ops.map_dma_buf = pox_sec_map;
		heap->buf_ops.unmap_dma_buf = pox_nopage_unmap;
		heap->buf_ops.mmap = pox_sec_mmap;
		heap->buf_ops.vmap = pox_sec_vmap;
		heap->buf_ops.vunmap = pox_sec_vunmap;
		heap->buf_ops.begin_cpu_access = pox_nopage_cpu_access;
		heap->buf_ops.end_cpu_access = pox_nopage_cpu_access;
	}
#endif
	if (ops == &pox_carveout_ops) {
		heap->buf_ops.attach = pox_nopage_attach;
		heap->buf_ops.detach = pox_nopage_detach;
		heap->buf_ops.map_dma_buf = pox_carveout_map;
		heap->buf_ops.unmap_dma_buf = pox_nopage_unmap;
		heap->buf_ops.mmap = pox_carveout_mmap;
		heap->buf_ops.vmap = pox_carveout_vmap;
		heap->buf_ops.vunmap = pox_carveout_vunmap;
		heap->buf_ops.begin_cpu_access = pox_nopage_cpu_access;
		heap->buf_ops.end_cpu_access = pox_nopage_cpu_access;
	}

	ret = ion_device_add_heap(heap);
	if (ret) {
		pr_err("pox_ion: cannot add heap %s: %d\n", name, ret);
		kfree(heap);
	}
	return ret;
}

/* after the ION device, which is a subsys_initcall */
static int __init pox_ion_heaps_init(void)
{
	pox_add_heap(ION_HEAP_TYPE_MULTIMEDIA, "ion_mm_heap", &pox_mm_ops);
	pox_add_heap(ION_HEAP_TYPE_MULTIMEDIA_FOR_CAMERA,
		     "ion_mm_heap_for_camera", &pox_camera_ops);
	pox_add_heap(ION_HEAP_TYPE_MULTIMEDIA_MAP_MVA,
		     "ion_mm_heap_for_va2mva", &pox_map_ops);
	pox_add_heap(ION_HEAP_TYPE_MULTIMEDIA_PA2MVA,
		     "ion_mm_heap_for_pa2mva", &pox_map_ops);

#ifdef CONFIG_MTK_TRUSTED_MEMORY_SUBSYSTEM
	pox_add_heap(ION_HEAP_TYPE_MULTIMEDIA_SEC, "ion_sec_heap",
		     &pox_sec_ops);
	pox_add_heap(ION_HEAP_TYPE_MULTIMEDIA_PROT, "ion_sec_heap_protected",
		     &pox_sec_ops);
	pox_add_heap(ION_HEAP_TYPE_MULTIMEDIA_2D_FR, "ion_sec_heap_2d_fr",
		     &pox_sec_ops);
	pox_add_heap(ION_HEAP_TYPE_MULTIMEDIA_WFD, "ion_sec_heap_wfd",
		     &pox_sec_ops);
	pox_add_heap(ION_HEAP_TYPE_MULTIMEDIA_HAPP, "ion_sec_heap_happ",
		     &pox_sec_ops);
	pox_add_heap(ION_HEAP_TYPE_MULTIMEDIA_HAPP_EXTRA,
		     "ion_sec_heap_happ_mem", &pox_sec_ops);
	pox_add_heap(ION_HEAP_TYPE_MULTIMEDIA_SDSP, "ion_sec_heap_sdsp",
		     &pox_sec_ops);
	pox_add_heap(ION_HEAP_TYPE_MULTIMEDIA_SDSP_SHARED,
		     "ion_sec_heap_sdsp_shared", &pox_sec_ops);
#endif

	if (pox_carveout_base && pox_carveout_size) {
		pox_carveout_pool = gen_pool_create(PAGE_SHIFT, -1);
		if (!pox_carveout_pool)
			return -ENOMEM;
		if (gen_pool_add(pox_carveout_pool, pox_carveout_base,
				 pox_carveout_size, -1)) {
			gen_pool_destroy(pox_carveout_pool);
			return -ENOMEM;
		}
		pox_add_heap(POX_ION_CARVEOUT_ID, "ion_carveout_heap",
			     &pox_carveout_ops);
	}
	return 0;
}
subsys_initcall_sync(pox_ion_heaps_init);
