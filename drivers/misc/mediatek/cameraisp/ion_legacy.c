// SPDX-License-Identifier: GPL-2.0
/*
 * The 4.14 ION clients and handles on top of the 5.10 ION core, dma-buf and
 * M4U, with the MediaTek custom commands. The in-kernel camera drivers use
 * the client API; /dev/ion (ion/mtk/ion_legacy_user.c) uses the same clients.
 *
 * As in 4.14, ion_phys() of a MediaTek buffer returns its M4U address, and
 * that address belongs to the buffer, not to one handle on it.
 */
#include <linux/capability.h>
#include <linux/dma-buf.h>
#include <linux/dma-mapping.h>
#include <linux/err.h>
#include <linux/file.h>
#include <linux/idr.h>
#include <linux/init.h>
#include <linux/list.h>
#include <linux/mm.h>
#include <linux/mmap_lock.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <asm/cacheflush.h>

#include "ion_private.h"

/*
 * The core allocator. Wrapped before the vendor headers, which rename
 * ion_alloc and ion_free for the client API of the same names.
 */
static struct dma_buf *mtk_ion_core_alloc(size_t len, unsigned int heap_id_mask,
					  unsigned int flags)
{
	return ion_alloc(len, heap_id_mask, flags);
}

#include "ion_drv.h"
#include "mtk_ion.h"
#include "m4u.h"
#include "ion_legacy.h"

struct ion_client {
	struct mutex lock;
	struct list_head handles;
	struct idr idr;
	char dbg_name[MTK_ION_DBG_NAME_LEN];
};

enum mtk_ion_kind {
	MTK_ION_DMABUF,		/* allocated or imported dma-buf */
	MTK_ION_VA,		/* MAP_MVA heap: an existing mapping */
	MTK_ION_PA,		/* PA2MVA heap: a physical range */
};

struct ion_handle {
	struct list_head node;
	int id;
	unsigned int ref;
	size_t size;
	enum mtk_ion_kind kind;

	struct dma_buf *dmabuf;
	struct ion_buffer *buffer;	/* NULL if another exporter's */
	struct dma_buf_attachment *attach;
	struct sg_table *sgt;

	/*
	 * The buffer's own for MediaTek heaps, else own_info; NULL for
	 * carveout.
	 */
	struct mtk_ion_info *info;
	struct mtk_ion_info *own_info;

	unsigned long addr;		/* MTK_ION_VA, MTK_ION_PA */
	struct sg_table pa_table;	/* MTK_ION_PA */

	void *vaddr;
	unsigned int kmap_count;
};

enum mtk_cache_op {
	MTK_CLEAN,
	MTK_INVAL,
	MTK_FLUSH,
};

static struct platform_device *mtk_ion_dev;

/* 4.14 users only test this and hand it to ion_client_create() */
struct ion_device *g_ion_device;

/* ----------------------------------------------------- clients, handles */

struct ion_client *mtk_ion_client_new(const char *name)
{
	struct ion_client *client;

	client = kzalloc(sizeof(*client), GFP_KERNEL);
	if (!client)
		return ERR_PTR(-ENOMEM);

	mutex_init(&client->lock);
	INIT_LIST_HEAD(&client->handles);
	idr_init(&client->idr);
	if (name)
		strscpy(client->dbg_name, name, sizeof(client->dbg_name));
	return client;
}

struct ion_client *ion_client_create(struct ion_device *dev, const char *name)
{
	return mtk_ion_client_new(name);
}

static void mtk_ion_release(struct ion_handle *handle)
{
	if (handle->own_info) {
		mtk_ion_info_unmap(handle->own_info, handle->size);
		kfree(handle->own_info);
	}
	if (handle->kind == MTK_ION_PA)
		sg_free_table(&handle->pa_table);
	if (handle->vaddr)
		dma_buf_vunmap(handle->dmabuf, handle->vaddr);
	if (handle->attach) {
		if (handle->sgt)
			dma_buf_unmap_attachment(handle->attach, handle->sgt,
						 DMA_BIDIRECTIONAL);
		dma_buf_detach(handle->dmabuf, handle->attach);
	}
	if (handle->dmabuf)
		dma_buf_put(handle->dmabuf);
	kfree(handle);
}

static bool mtk_ion_valid(struct ion_client *client, struct ion_handle *handle)
{
	struct ion_handle *h;

	list_for_each_entry(h, &client->handles, node)
		if (h == handle)
			return true;
	return false;
}

/* client->lock held */
static int mtk_ion_add(struct ion_client *client, struct ion_handle *handle)
{
	int id = idr_alloc(&client->idr, handle, 1, 0, GFP_KERNEL);

	if (id < 0)
		return id;
	handle->id = id;
	list_add(&handle->node, &client->handles);
	return 0;
}

/* client->lock held */
static void mtk_ion_put_locked(struct ion_client *client,
			       struct ion_handle *handle)
{
	if (--handle->ref)
		return;
	idr_remove(&client->idr, handle->id);
	list_del(&handle->node);
	mtk_ion_release(handle);
}

void mtk_ion_client_free(struct ion_client *client)
{
	struct ion_handle *handle, *tmp;

	if (IS_ERR_OR_NULL(client))
		return;

	list_for_each_entry_safe(handle, tmp, &client->handles, node) {
		list_del(&handle->node);
		mtk_ion_release(handle);
	}
	idr_destroy(&client->idr);
	kfree(client);
}

void ion_client_destroy(struct ion_client *client)
{
	mtk_ion_client_free(client);
}

static struct ion_handle *mtk_ion_new_handle(enum mtk_ion_kind kind)
{
	struct ion_handle *handle;

	handle = kzalloc(sizeof(*handle), GFP_KERNEL);
	if (!handle)
		return NULL;

	handle->ref = 1;
	handle->kind = kind;
	return handle;
}

static int mtk_ion_own_info(struct ion_handle *handle)
{
	handle->own_info = kzalloc(sizeof(*handle->own_info), GFP_KERNEL);
	if (!handle->own_info)
		return -ENOMEM;
	mtk_ion_info_init(handle->own_info);
	handle->info = handle->own_info;
	return 0;
}

/* takes the reference on dmabuf, also on failure */
static struct ion_handle *mtk_ion_dmabuf_handle(struct dma_buf *dmabuf)
{
	struct ion_handle *handle;

	handle = mtk_ion_new_handle(MTK_ION_DMABUF);
	if (!handle) {
		dma_buf_put(dmabuf);
		return ERR_PTR(-ENOMEM);
	}
	handle->dmabuf = dmabuf;
	handle->size = dmabuf->size;
	handle->buffer = ion_dmabuf_buffer(dmabuf);
	if (handle->buffer) {
		if (mtk_ion_buffer_carveout(handle->buffer, NULL))
			return handle;
		handle->info = mtk_ion_buffer_info(handle->buffer);
	}
	if (!handle->info && mtk_ion_own_info(handle)) {
		mtk_ion_release(handle);
		return ERR_PTR(-ENOMEM);
	}
	return handle;
}

static struct ion_handle *mtk_ion_address_handle(enum mtk_ion_kind kind,
						 unsigned long addr,
						 size_t len)
{
	struct ion_handle *handle;

	if (len > MTK_ION_MAX_ALLOC || addr + len < addr)
		return ERR_PTR(-EINVAL);

	handle = mtk_ion_new_handle(MTK_ION_VA);
	if (!handle)
		return ERR_PTR(-ENOMEM);
	handle->addr = addr;
	handle->size = len;

	if (kind == MTK_ION_PA) {
		if (sg_alloc_table(&handle->pa_table, 1, GFP_KERNEL)) {
			kfree(handle);
			return ERR_PTR(-ENOMEM);
		}
		sg_dma_address(handle->pa_table.sgl) = addr;
		sg_dma_len(handle->pa_table.sgl) = len;
		handle->pa_table.sgl->length = len;
		handle->kind = MTK_ION_PA;
	}

	if (mtk_ion_own_info(handle)) {
		mtk_ion_release(handle);
		return ERR_PTR(-ENOMEM);
	}
	return handle;
}

static struct ion_handle *mtk_ion_alloc_handle(size_t len, size_t align,
					       unsigned int heap_id_mask,
					       unsigned int flags)
{
	struct dma_buf *dmabuf;

	if (!len)
		return ERR_PTR(-EINVAL);

	/* C2 audio decoders cannot name a heap */
	if (heap_id_mask == ~0U)
		heap_id_mask = ION_HEAP_MULTIMEDIA_MASK;

	/* for these two heaps "align" carries the address to map */
	if (heap_id_mask == ION_HEAP_MULTIMEDIA_MAP_MVA_MASK)
		return mtk_ion_address_handle(MTK_ION_VA, align, len);
	if (heap_id_mask == ION_HEAP_MULTIMEDIA_PA2MVA_MASK)
		return mtk_ion_address_handle(MTK_ION_PA, align, len);

	if (align > PAGE_SIZE &&
	    (heap_id_mask & (ION_HEAP_MULTIMEDIA_MASK |
			     ION_HEAP_CAMERA_MASK)))
		return ERR_PTR(-EINVAL);
	if (len > MTK_ION_MAX_ALLOC)
		return ERR_PTR(-EINVAL);

	dmabuf = mtk_ion_core_alloc(PAGE_ALIGN(len), heap_id_mask, flags);
	if (IS_ERR(dmabuf))
		return ERR_CAST(dmabuf);
	return mtk_ion_dmabuf_handle(dmabuf);
}

/* returns the handle, referenced by the client; client->lock not held */
static struct ion_handle *mtk_ion_insert(struct ion_client *client,
					 struct ion_handle *handle)
{
	int ret;

	if (IS_ERR(handle))
		return handle;

	mutex_lock(&client->lock);
	ret = mtk_ion_add(client, handle);
	mutex_unlock(&client->lock);
	if (ret) {
		mtk_ion_release(handle);
		return ERR_PTR(ret);
	}
	return handle;
}

struct ion_handle *ion_alloc(struct ion_client *client, size_t len,
			     size_t align, unsigned int heap_id_mask,
			     unsigned int flags)
{
	if (IS_ERR_OR_NULL(client))
		return ERR_PTR(-EINVAL);

	return mtk_ion_insert(client, mtk_ion_alloc_handle(len, align,
							   heap_id_mask,
							   flags));
}

int mtk_ion_user_alloc(struct ion_client *client, size_t len, size_t align,
		       unsigned int heap_id_mask, unsigned int flags)
{
	struct ion_handle *handle;
	int ret, id;

	if (heap_id_mask == ION_HEAP_MULTIMEDIA_MAP_MVA_MASK) {
		/* never let a process name kernel memory */
		align = untagged_addr(align);
		if (!current->mm || !access_ok((void __user *)align, len))
			return -EFAULT;
	} else if (heap_id_mask == ION_HEAP_MULTIMEDIA_PA2MVA_MASK) {
		/* any physical page could be handed to a device */
		if (!capable(CAP_SYS_RAWIO))
			return -EPERM;
	}

	handle = mtk_ion_alloc_handle(len, align, heap_id_mask, flags);
	if (IS_ERR(handle))
		return PTR_ERR(handle);

	mutex_lock(&client->lock);
	ret = mtk_ion_add(client, handle);
	id = handle->id;
	mutex_unlock(&client->lock);
	if (ret) {
		mtk_ion_release(handle);
		return ret;
	}
	return id;
}

/* takes the reference on dmabuf; one handle per buffer and client */
static struct ion_handle *mtk_ion_import_locked(struct ion_client *client,
						struct dma_buf *dmabuf)
{
	struct ion_handle *handle;
	int ret;

	list_for_each_entry(handle, &client->handles, node) {
		if (handle->dmabuf == dmabuf) {
			handle->ref++;
			dma_buf_put(dmabuf);
			return handle;
		}
	}

	handle = mtk_ion_dmabuf_handle(dmabuf);
	if (IS_ERR(handle))
		return handle;
	ret = mtk_ion_add(client, handle);
	if (ret) {
		mtk_ion_release(handle);
		return ERR_PTR(ret);
	}
	return handle;
}

struct ion_handle *ion_import_dma_buf(struct ion_client *client,
				      struct dma_buf *dmabuf)
{
	struct ion_handle *handle;

	if (IS_ERR_OR_NULL(client) || IS_ERR_OR_NULL(dmabuf))
		return ERR_PTR(-EINVAL);

	get_dma_buf(dmabuf);
	mutex_lock(&client->lock);
	handle = mtk_ion_import_locked(client, dmabuf);
	mutex_unlock(&client->lock);
	return handle;
}

struct ion_handle *ion_import_dma_buf_fd(struct ion_client *client, int fd)
{
	struct ion_handle *handle;
	struct dma_buf *dmabuf;

	if (IS_ERR_OR_NULL(client))
		return ERR_PTR(-EINVAL);

	dmabuf = dma_buf_get(fd);
	if (IS_ERR(dmabuf))
		return ERR_CAST(dmabuf);

	mutex_lock(&client->lock);
	handle = mtk_ion_import_locked(client, dmabuf);
	mutex_unlock(&client->lock);
	return handle;
}

int mtk_ion_user_import(struct ion_client *client, int fd)
{
	struct ion_handle *handle;
	struct dma_buf *dmabuf;
	int ret;

	dmabuf = dma_buf_get(fd);
	if (IS_ERR(dmabuf))
		return PTR_ERR(dmabuf);

	/* as in 4.14, only ION's own buffers */
	if (!ion_dmabuf_buffer(dmabuf)) {
		dma_buf_put(dmabuf);
		return -EINVAL;
	}

	mutex_lock(&client->lock);
	handle = mtk_ion_import_locked(client, dmabuf);
	ret = IS_ERR(handle) ? PTR_ERR(handle) : handle->id;
	mutex_unlock(&client->lock);
	return ret;
}

void ion_free(struct ion_client *client, struct ion_handle *handle)
{
	if (IS_ERR_OR_NULL(client))
		return;

	mutex_lock(&client->lock);
	if (!mtk_ion_valid(client, handle))
		WARN(1, "mtk_ion: free of an unknown handle\n");
	else
		mtk_ion_put_locked(client, handle);
	mutex_unlock(&client->lock);
}

int mtk_ion_user_free(struct ion_client *client, int id)
{
	struct ion_handle *handle;

	mutex_lock(&client->lock);
	handle = idr_find(&client->idr, id);
	if (handle)
		mtk_ion_put_locked(client, handle);
	mutex_unlock(&client->lock);
	return handle ? 0 : -EINVAL;
}

static int mtk_ion_share_fd(struct dma_buf *dmabuf)
{
	int fd = dma_buf_fd(dmabuf, O_CLOEXEC);

	if (fd < 0)
		dma_buf_put(dmabuf);
	return fd;
}

struct dma_buf *ion_share_dma_buf(struct ion_client *client,
				  struct ion_handle *handle)
{
	struct dma_buf *dmabuf = ERR_PTR(-EINVAL);

	if (IS_ERR_OR_NULL(client))
		return dmabuf;

	mutex_lock(&client->lock);
	if (mtk_ion_valid(client, handle) && handle->dmabuf) {
		dmabuf = handle->dmabuf;
		get_dma_buf(dmabuf);
	}
	mutex_unlock(&client->lock);
	return dmabuf;
}

int ion_share_dma_buf_fd(struct ion_client *client, struct ion_handle *handle)
{
	struct dma_buf *dmabuf = ion_share_dma_buf(client, handle);

	if (IS_ERR(dmabuf))
		return PTR_ERR(dmabuf);
	return mtk_ion_share_fd(dmabuf);
}

/* the VA/PA to M4U handles have no memory of their own to share */
int mtk_ion_user_share(struct ion_client *client, int id)
{
	struct ion_handle *handle;
	struct dma_buf *dmabuf = NULL;

	mutex_lock(&client->lock);
	handle = idr_find(&client->idr, id);
	if (handle && handle->dmabuf) {
		dmabuf = handle->dmabuf;
		get_dma_buf(dmabuf);
	}
	mutex_unlock(&client->lock);
	return dmabuf ? mtk_ion_share_fd(dmabuf) : -EINVAL;
}

/* ------------------------------------------------------ kernel mappings */

void *ion_map_kernel(struct ion_client *client, struct ion_handle *handle)
{
	void *vaddr = NULL;

	if (IS_ERR_OR_NULL(client))
		return NULL;

	mutex_lock(&client->lock);
	if (mtk_ion_valid(client, handle) && handle->dmabuf) {
		if (!handle->vaddr)
			handle->vaddr = dma_buf_vmap(handle->dmabuf);
		if (IS_ERR(handle->vaddr))
			handle->vaddr = NULL;
		if (handle->vaddr)
			handle->kmap_count++;
		vaddr = handle->vaddr;
	}
	mutex_unlock(&client->lock);
	return vaddr;
}

void ion_unmap_kernel(struct ion_client *client, struct ion_handle *handle)
{
	if (IS_ERR_OR_NULL(client))
		return;

	mutex_lock(&client->lock);
	if (mtk_ion_valid(client, handle) && handle->kmap_count &&
	    !--handle->kmap_count) {
		dma_buf_vunmap(handle->dmabuf, handle->vaddr);
		handle->vaddr = NULL;
	}
	mutex_unlock(&client->lock);
}

/* ------------------------------------------------------- M4U addresses */

/* another exporter's or a system heap buffer: ask the dma-buf for pages */
static int mtk_ion_map_device(struct ion_handle *handle)
{
	struct dma_buf_attachment *attach;
	struct sg_table *sgt;

	if (handle->sgt)
		return 0;

	attach = dma_buf_attach(handle->dmabuf, &mtk_ion_dev->dev);
	if (IS_ERR(attach))
		return PTR_ERR(attach);

	sgt = dma_buf_map_attachment(attach, DMA_BIDIRECTIONAL);
	if (IS_ERR_OR_NULL(sgt)) {
		dma_buf_detach(handle->dmabuf, attach);
		return sgt ? PTR_ERR(sgt) : -ENOMEM;
	}

	handle->attach = attach;
	handle->sgt = sgt;
	return 0;
}

static bool mtk_ion_port_ok(int port)
{
	return port >= -1 && port < M4U_PORT_UNKNOWN;
}

static int mtk_ion_domain(int port)
{
	return port >= M4U_PORT_VPU ? 1 : 0;
}

/* ion_mm_heap_phys() of 4.14, client->lock held */
static int mtk_ion_phys_locked(struct ion_handle *handle,
			       ion_phys_addr_t *addr, size_t *len)
{
	struct mtk_ion_info *info = handle->info;
	struct port_mva_info_t port_info = {};
	struct sg_table *table = NULL;
	unsigned int *slot;
	phys_addr_t pa;
	u32 sec_handle;
	int port, domain, ret = 0;
	bool fixed;

	if (handle->buffer) {
		if (mtk_ion_buffer_secure(handle->buffer, &sec_handle)) {
			*addr = sec_handle;
			*len = handle->size;
			return 0;
		}
		if (mtk_ion_buffer_carveout(handle->buffer, &pa)) {
			*addr = pa;
			*len = handle->size;
			return 0;
		}
	}

	fixed = (*(unsigned int *)addr & 0xffff) == ION_FLAG_GET_FIXED_PHYS &&
		*(unsigned int *)len == ION_FLAG_GET_FIXED_PHYS;

	mutex_lock(&info->lock);
	port = fixed ? info->fix_module_id : info->module_id;
	if (port < 0) {
		ret = -EDOM;
		goto unlock;
	}
	domain = mtk_ion_domain(port);

	slot = fixed ? &info->fix_mva[domain] : &info->mva[domain];
	if (*slot)
		goto out;

	port_info.emoduleid = port;
	port_info.cache_coherent = info->coherent;
	port_info.security = info->security;
	port_info.buf_size = handle->size;
	if (fixed) {
		port_info.flags = M4U_FLAGS_FIX_MVA;
		port_info.iova_start = info->iova_start[domain];
		port_info.iova_end = info->iova_end[domain];
		if (port_info.iova_start == port_info.iova_end)
			port_info.mva = port_info.iova_start;
	}

	switch (handle->kind) {
	case MTK_ION_DMABUF:
		if (handle->buffer && !handle->own_info) {
			table = handle->buffer->sg_table;
		} else {
			ret = mtk_ion_map_device(handle);
			table = handle->sgt;
		}
		break;
	case MTK_ION_PA:
		table = &handle->pa_table;
		port_info.flags |= M4U_FLAGS_SG_READY;
		break;
	case MTK_ION_VA:
		if (handle->addr < PAGE_OFFSET && !current->mm) {
			ret = -EINVAL;
			break;
		}
		/*
		 * M4U owns a table that comes with an address: it destroys it
		 * on failure and when the mapping is released.
		 */
		table = m4u_create_sgtable(handle->addr, handle->size);
		if (IS_ERR_OR_NULL(table))
			ret = -ENOMEM;
		port_info.va = handle->addr;
		port_info.flags |= M4U_FLAGS_SG_READY;
		break;
	}
	if (ret)
		goto unlock;

	ret = m4u_alloc_mva_sg(&port_info, table);
	if (ret < 0)
		goto unlock;
	ret = 0;
	*slot = port_info.mva;
	if (fixed)
		info->fix_port[domain] = port;
	else
		info->port[domain] = port;
out:
	*addr = *slot;
	*len = handle->size;
unlock:
	mutex_unlock(&info->lock);
	return ret;
}

int ion_phys(struct ion_client *client, struct ion_handle *handle,
	     ion_phys_addr_t *addr, size_t *len)
{
	int ret = -EINVAL;

	if (IS_ERR_OR_NULL(client))
		return ret;

	mutex_lock(&client->lock);
	if (mtk_ion_valid(client, handle))
		ret = mtk_ion_phys_locked(handle, addr, len);
	mutex_unlock(&client->lock);
	return ret;
}

/* ------------------------------------------------------ cache upkeep */

static void mtk_ion_sync_va(void *va, size_t len, enum mtk_cache_op op)
{
	unsigned long start = (unsigned long)va;

	if (op == MTK_CLEAN)
		dcache_clean_poc(start, start + len);
	else if (op == MTK_INVAL)
		dcache_inval_poc(start, start + len);
	else
		dcache_clean_inval_poc(start, start + len);
}

static void mtk_ion_sync_table(struct sg_table *table, size_t offset,
			       size_t len, enum mtk_cache_op op)
{
	struct scatterlist *sg;
	int i;

	for_each_sg(table->sgl, sg, table->orig_nents, i) {
		size_t chunk;

		if (!len)
			break;
		if (offset >= sg->length) {
			offset -= sg->length;
			continue;
		}
		chunk = min_t(size_t, sg->length - offset, len);
		if (sg_page(sg))
			mtk_ion_sync_va(page_address(sg_page(sg)) +
					sg->offset + offset, chunk, op);
		len -= chunk;
		offset = 0;
	}
}

static int mtk_ion_sync_range(struct ion_handle *handle, size_t offset,
			      size_t len, enum mtk_cache_op op)
{
	struct sg_table *table;
	int ret;

	if (handle->buffer && !handle->own_info) {
		if (mtk_ion_buffer_secure(handle->buffer, NULL))
			return -EINVAL;
		/* carveout is only ever mapped uncached */
		if (mtk_ion_buffer_carveout(handle->buffer, NULL))
			return 0;
		table = handle->buffer->sg_table;
	} else {
		ret = mtk_ion_map_device(handle);
		if (ret)
			return ret;
		table = handle->sgt;
	}
	mtk_ion_sync_table(table, offset, len, op);
	return 0;
}

/* a process address that is not a mapping of an ION buffer: pin each page */
static int mtk_ion_sync_user(unsigned long va, size_t len,
			     enum mtk_cache_op op)
{
	while (len) {
		size_t chunk = min_t(size_t, len,
				     PAGE_SIZE - offset_in_page(va));
		struct page *page;

		if (get_user_pages_fast(va & PAGE_MASK, 1,
					op == MTK_INVAL ? FOLL_WRITE : 0,
					&page) != 1)
			return -EFAULT;
		mtk_ion_sync_va(page_address(page) + offset_in_page(va),
				chunk, op);
		put_page(page);
		va += chunk;
		len -= chunk;
		cond_resched();
	}
	return 0;
}

/* where in the buffer does this process address lie? */
static bool mtk_ion_user_offset(struct ion_handle *handle, unsigned long va,
				size_t len, size_t *offset)
{
	struct vm_area_struct *vma;
	bool found = false;
	size_t off;

	if (!current->mm || !handle->dmabuf)
		return false;

	mmap_read_lock(current->mm);
	vma = find_vma(current->mm, va);
	if (vma && vma->vm_start <= va && len <= vma->vm_end - va &&
	    vma->vm_file == handle->dmabuf->file) {
		off = va - vma->vm_start + (vma->vm_pgoff << PAGE_SHIFT);
		if (off <= handle->size && len <= handle->size - off) {
			*offset = off;
			found = true;
		}
	}
	mmap_read_unlock(current->mm);
	return found;
}

/* ION_SYS_CACHE_SYNC, client->lock held */
static int mtk_ion_cache_sync(struct ion_handle *handle,
			      struct ion_sys_cache_sync_param *p,
			      bool from_kernel)
{
	unsigned long va = (unsigned long)p->va;
	size_t len = p->size, offset = 0;
	enum mtk_cache_op op;
	int i;

	switch (p->sync_type) {
	case ION_CACHE_CLEAN_BY_RANGE:
	case ION_CACHE_CLEAN_BY_RANGE_USE_PA:
		op = MTK_CLEAN;
		break;
	case ION_CACHE_INVALID_BY_RANGE:
	case ION_CACHE_INVALID_BY_RANGE_USE_PA:
		op = MTK_INVAL;
		break;
	case ION_CACHE_FLUSH_BY_RANGE:
	case ION_CACHE_FLUSH_BY_RANGE_USE_PA:
		op = MTK_FLUSH;
		break;
	default:
		/* 4.14 refuses the "all" operations too */
		return -EINVAL;
	}

	/* by M4U address */
	if (p->sync_type >= ION_CACHE_CLEAN_BY_RANGE_USE_PA) {
		struct mtk_ion_info *info = handle->info;

		for (i = 0; info && i < 2 * MTK_ION_DOMAINS; i++) {
			unsigned int mva = i < MTK_ION_DOMAINS ?
				info->mva[i] :
				info->fix_mva[i - MTK_ION_DOMAINS];

			if (mva && p->iova >= mva &&
			    p->iova - mva <= handle->size &&
			    len <= handle->size - (p->iova - mva)) {
				if (handle->kind != MTK_ION_DMABUF)
					return -EINVAL;
				return mtk_ion_sync_range(handle,
							  p->iova - mva,
							  len, op);
			}
		}
		return -EINVAL;
	}

	/* the whole buffer */
	if (!va || !len) {
		if (handle->kind != MTK_ION_DMABUF)
			return -EINVAL;
		return mtk_ion_sync_range(handle, 0, handle->size, op);
	}

	va = untagged_addr(va);
	if (va >= PAGE_OFFSET) {
		/* only drivers have kernel addresses to give */
		if (!from_kernel)
			return -EFAULT;
		mtk_ion_sync_va((void *)va, len, op);
		return 0;
	}
	if (!access_ok((void __user *)va, len) || len > MTK_ION_MAX_ALLOC)
		return -EFAULT;

	if (handle->kind != MTK_ION_DMABUF)
		return mtk_ion_sync_user(va, len, op);

	if (mtk_ion_user_offset(handle, va, len, &offset))
		return mtk_ion_sync_range(handle, offset, len, op);

	/*
	 * Unknown mapping: the whole buffer covers the range. Invalidating
	 * more than asked would lose data, so write it back first.
	 */
	return mtk_ion_sync_range(handle, 0, handle->size,
				  op == MTK_INVAL ? MTK_FLUSH : op);
}

/* ION_IOC_SYNC */
int mtk_ion_user_sync(int fd)
{
	struct ion_buffer *buffer;
	struct dma_buf *dmabuf;
	int ret = 0;

	dmabuf = dma_buf_get(fd);
	if (IS_ERR(dmabuf))
		return PTR_ERR(dmabuf);

	buffer = ion_dmabuf_buffer(dmabuf);
	if (!buffer || mtk_ion_buffer_secure(buffer, NULL))
		ret = -EINVAL;
	else if (!mtk_ion_buffer_carveout(buffer, NULL))
		mtk_ion_sync_table(buffer->sg_table, 0, buffer->size,
				   MTK_CLEAN);

	dma_buf_put(dmabuf);
	return ret;
}

/* ------------------------------------------------ MediaTek commands */

/* a command names its handle by id (user space) or pointer (drivers) */
static struct ion_handle *mtk_ion_resolve(struct ion_client *client,
					  const void *field, bool from_kernel)
{
	struct ion_handle *handle;

	if (!from_kernel)
		return idr_find(&client->idr, *(const int *)field);

	handle = *(struct ion_handle * const *)field;
	return mtk_ion_valid(client, handle) ? handle : NULL;
}

static long mtk_ion_dma_op(struct ion_client *client,
			   struct ion_dma_param *p, bool from_kernel)
{
	enum dma_data_direction dir;
	bool map, unmap;

	switch (p->dma_type) {
	case ION_DMA_MAP_AREA:
	case ION_DMA_UNMAP_AREA:
	case ION_DMA_FLUSH_BY_RANGE:
		/* 4.14 does nothing for these when a process asks */
		if (!from_kernel)
			return 0;
		if (!mtk_ion_resolve(client, &p->handle, true))
			return -EINVAL;
		break;
	case ION_DMA_MAP_AREA_VA:
	case ION_DMA_UNMAP_AREA_VA:
	case ION_DMA_FLUSH_BY_RANGE_USE_VA:
		break;
	case ION_DMA_CACHE_FLUSH_ALL:
		return 0;
	default:
		return -EFAULT;
	}

	/* they all act on a kernel address */
	if (!from_kernel || (unsigned long)p->va < PAGE_OFFSET || !p->size)
		return -EINVAL;

	map = p->dma_type == ION_DMA_MAP_AREA ||
	      p->dma_type == ION_DMA_MAP_AREA_VA;
	unmap = p->dma_type == ION_DMA_UNMAP_AREA ||
		p->dma_type == ION_DMA_UNMAP_AREA_VA;
	dir = p->dma_dir == ION_DMA_FROM_DEVICE ? DMA_FROM_DEVICE :
	      p->dma_dir == ION_DMA_TO_DEVICE ? DMA_TO_DEVICE :
	      DMA_BIDIRECTIONAL;

	if (map)
		__dma_map_area(p->va, p->size, dir);
	else if (unmap)
		__dma_unmap_area(p->va, p->size, dir);
	else
		__dma_flush_area(p->va, p->size);
	return 0;
}

static long mtk_ion_sys(struct ion_client *client, struct ion_sys_data *data,
			bool from_kernel)
{
	struct ion_handle *handle;
	long ret = 0;

	mutex_lock(&client->lock);
	switch (data->sys_cmd) {
	case ION_SYS_CACHE_SYNC:
		handle = mtk_ion_resolve(client,
					 &data->cache_sync_param.handle,
					 from_kernel);
		ret = handle ? mtk_ion_cache_sync(handle,
						  &data->cache_sync_param,
						  from_kernel) : -EINVAL;
		break;
	case ION_SYS_GET_PHYS: {
		struct ion_sys_get_phys_param *p = &data->get_phys_param;
		ion_phys_addr_t addr = p->phy_addr;
		size_t len = p->len;

		handle = mtk_ion_resolve(client, &p->handle, from_kernel);
		if (!handle) {
			ret = -EINVAL;
		} else if (mtk_ion_phys_locked(handle, &addr, &len)) {
			p->phy_addr = 0;
			p->len = 0;
			ret = -EFAULT;
		} else {
			p->phy_addr = addr;
			p->len = len;
		}
		break;
	}
	case ION_SYS_SET_CLIENT_NAME:
		/* need not be terminated */
		memcpy(client->dbg_name, data->client_name_param.name,
		       sizeof(client->dbg_name) - 1);
		client->dbg_name[sizeof(client->dbg_name) - 1] = '\0';
		break;
	case ION_SYS_DMA_OP:
		ret = mtk_ion_dma_op(client, &data->dma_param, from_kernel);
		break;
	default:
		ret = -EFAULT;
		break;
	}
	mutex_unlock(&client->lock);
	return ret;
}

static void mtk_ion_config(struct mtk_ion_info *info, bool ext, int port,
			   unsigned int security, unsigned int coherent,
			   unsigned int iova_start, unsigned int iova_end)
{
	int domain = mtk_ion_domain(port);

	mutex_lock(&info->lock);
	info->security = security;
	info->coherent = coherent;
	if (ext) {
		info->iova_start[domain] = iova_start;
		info->iova_end[domain] = iova_end;
		info->fix_module_id = port;
	} else {
		info->module_id = port;
	}
	mutex_unlock(&info->lock);
}

static long mtk_ion_mm(struct ion_client *client, struct ion_mm_data *data,
		       bool from_kernel)
{
	struct ion_handle *handle;
	long ret = 0;

	mutex_lock(&client->lock);
	switch (data->mm_cmd) {
	case ION_MM_CONFIG_BUFFER:
	case ION_MM_CONFIG_BUFFER_EXT: {
		struct ion_mm_config_buffer_param *p =
			&data->config_buffer_param;

		handle = mtk_ion_resolve(client, &p->handle, from_kernel);
		if (!handle || !mtk_ion_port_ok(p->module_id)) {
			ret = -EINVAL;
			break;
		}
		if (handle->info)
			mtk_ion_config(handle->info,
				       data->mm_cmd == ION_MM_CONFIG_BUFFER_EXT,
				       p->module_id, p->security, p->coherent,
				       p->reserve_iova_start,
				       p->reserve_iova_end);
		break;
	}
	case ION_MM_GET_IOVA:
	case ION_MM_GET_IOVA_EXT: {
		struct ion_mm_get_iova_param *p = &data->get_phys_param;
		ion_phys_addr_t addr = p->phy_addr;
		size_t len = p->len;

		handle = mtk_ion_resolve(client, &p->handle, from_kernel);
		if (!handle) {
			ret = -EINVAL;
			break;
		}
		if (!handle->info || p->module_id < 0 ||
		    !mtk_ion_port_ok(p->module_id)) {
			ret = -EFAULT;
			break;
		}
		mtk_ion_config(handle->info,
			       data->mm_cmd == ION_MM_GET_IOVA_EXT,
			       p->module_id, p->security, p->coherent,
			       p->reserve_iova_start, p->reserve_iova_end);
		if (mtk_ion_phys_locked(handle, &addr, &len)) {
			p->phy_addr = 0;
			p->len = 0;
			ret = -EFAULT;
		} else {
			p->phy_addr = addr;
			p->len = len;
		}
		break;
	}
	case ION_MM_SET_DEBUG_INFO:
	case ION_MM_GET_DEBUG_INFO: {
		struct ion_mm_buf_debug_info *p = &data->buf_debug_info_param;
		struct mtk_ion_info *info;

		handle = mtk_ion_resolve(client, &p->handle, from_kernel);
		if (!handle) {
			ret = -EINVAL;
			break;
		}
		info = handle->info;
		if (!info) {
			ret = -EFAULT;
			break;
		}
		mutex_lock(&info->lock);
		if (data->mm_cmd == ION_MM_SET_DEBUG_INFO) {
			memcpy(info->dbg_name, p->dbg_name,
			       sizeof(info->dbg_name) - 1);
			info->value[0] = p->value1;
			info->value[1] = p->value2;
			info->value[2] = p->value3;
			info->value[3] = p->value4;
		} else {
			memcpy(p->dbg_name, info->dbg_name,
			       sizeof(p->dbg_name));
			p->value1 = info->value[0];
			p->value2 = info->value[1];
			p->value3 = info->value[2];
			p->value4 = info->value[3];
		}
		mutex_unlock(&info->lock);
		break;
	}
	case ION_MM_ACQ_CACHE_POOL:
		mtk_ion_pool_acquire(data->pool_info_param.len);
		break;
	case ION_MM_QRY_CACHE_POOL:
		data->pool_info_param.ret = mtk_ion_pool_bytes();
		break;
	default:
		ret = -EFAULT;
		break;
	}
	mutex_unlock(&client->lock);
	return ret;
}

/* data is a struct ion_sys_data or ion_mm_data in kernel memory */
long mtk_ion_custom(struct ion_client *client, unsigned int cmd, void *data,
		    bool from_kernel)
{
	switch (cmd) {
	case ION_CMD_SYSTEM:
		return mtk_ion_sys(client, data, from_kernel);
	case ION_CMD_MULTIMEDIA:
		return mtk_ion_mm(client, data, from_kernel);
	default:
		return -ENOTTY;
	}
}

long ion_kernel_ioctl(struct ion_client *client, unsigned int cmd,
		      unsigned long arg)
{
	if (IS_ERR_OR_NULL(client) || !arg)
		return -EINVAL;

	return mtk_ion_custom(client, cmd, (void *)arg, true);
}

static int __init mtk_ion_init(void)
{
	struct platform_device *pdev;
	int ret;

	pdev = platform_device_register_simple("mtk-legacy-ion", -1, NULL, 0);
	if (IS_ERR(pdev))
		return PTR_ERR(pdev);

	ret = dma_coerce_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(64));
	if (ret) {
		platform_device_unregister(pdev);
		return ret;
	}

	mtk_ion_dev = pdev;
	g_ion_device = (struct ion_device *)pdev;
	return 0;
}
subsys_initcall(mtk_ion_init);
