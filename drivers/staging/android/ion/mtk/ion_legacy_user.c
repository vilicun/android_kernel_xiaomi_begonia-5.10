// SPDX-License-Identifier: GPL-2.0
/*
 * The 4.14 /dev/ion ioctls, for 64 and 32 bit processes. The 5.10 ioctls stay
 * in ion.c; the two sets differ in their numbers, except HEAP_QUERY, which is
 * the same in both and is left to ion.c.
 */
#include <linux/compat.h>
#include <linux/fs.h>
#include <linux/uaccess.h>

#include "ion_private.h"
#include "ion_drv.h"
#include "ion_legacy.h"

int mtk_ion_open(struct inode *inode, struct file *file)
{
	struct ion_client *client = mtk_ion_client_new(current->comm);

	if (IS_ERR(client))
		return PTR_ERR(client);
	file->private_data = client;
	return 0;
}

int mtk_ion_close(struct inode *inode, struct file *file)
{
	mtk_ion_client_free(file->private_data);
	return 0;
}

union mtk_ion_cmd_data {
	struct ion_sys_data sys;
	struct ion_mm_data mm;
};

static long mtk_ion_custom_user(struct ion_client *client, unsigned int cmd,
				void __user *arg)
{
	union mtk_ion_cmd_data data;
	size_t size;
	long ret;

	switch (cmd) {
	case ION_CMD_SYSTEM:
		size = sizeof(data.sys);
		break;
	case ION_CMD_MULTIMEDIA:
		size = sizeof(data.mm);
		break;
	case ION_CMD_MULTIMEDIA_SEC:
		return 0;	/* no such command in 4.14 either */
	default:
		return -ENOTTY;
	}

	memset(&data, 0, sizeof(data));
	if (copy_from_user(&data, arg, size))
		return -EFAULT;

	ret = mtk_ion_custom(client, cmd, &data, false);

	if (copy_to_user(arg, &data, size))
		return -EFAULT;
	return ret;
}

/* returns -ENOIOCTLCMD for what is not a 4.14 ioctl */
long mtk_ion_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct ion_client *client = file->private_data;
	void __user *uarg = (void __user *)arg;

	switch (cmd) {
	case MTK_ION_IOC_ALLOC: {
		struct mtk_ion_allocation_data data;
		int id;

		if (copy_from_user(&data, uarg, sizeof(data)))
			return -EFAULT;
		id = mtk_ion_user_alloc(client, data.len, data.align,
					data.heap_id_mask, data.flags);
		if (id < 0)
			return id;
		data.handle = id;
		if (copy_to_user(uarg, &data, sizeof(data))) {
			mtk_ion_user_free(client, id);
			return -EFAULT;
		}
		return 0;
	}
	case MTK_ION_IOC_FREE: {
		struct mtk_ion_handle_data data;

		if (copy_from_user(&data, uarg, sizeof(data)))
			return -EFAULT;
		return mtk_ion_user_free(client, data.handle);
	}
	case MTK_ION_IOC_SHARE:
	case MTK_ION_IOC_MAP:
	case MTK_ION_IOC_IMPORT:
	case MTK_ION_IOC_SYNC: {
		struct mtk_ion_fd_data data;
		int ret;

		if (copy_from_user(&data, uarg, sizeof(data)))
			return -EFAULT;

		if (cmd == MTK_ION_IOC_SYNC)
			return mtk_ion_user_sync(data.fd);

		if (cmd == MTK_ION_IOC_IMPORT) {
			ret = mtk_ion_user_import(client, data.fd);
			if (ret < 0)
				return ret;
			data.handle = ret;
			if (copy_to_user(uarg, &data, sizeof(data))) {
				mtk_ion_user_free(client, data.handle);
				return -EFAULT;
			}
			return 0;
		}

		ret = mtk_ion_user_share(client, data.handle);
		if (ret < 0)
			return ret;
		data.fd = ret;
		/* the fd is installed already; the process closes it on exit */
		if (copy_to_user(uarg, &data, sizeof(data)))
			return -EFAULT;
		return 0;
	}
	case MTK_ION_IOC_CUSTOM: {
		struct mtk_ion_custom_data data;

		if (copy_from_user(&data, uarg, sizeof(data)))
			return -EFAULT;
		return mtk_ion_custom_user(client, data.cmd,
					   (void __user *)data.arg);
	}
	default:
		return -ENOIOCTLCMD;
	}
}

#ifdef CONFIG_COMPAT

/* the layouts of compat_ion.c in 4.14 */
struct compat_ion_allocation_data {
	compat_size_t len;
	compat_size_t align;
	compat_uint_t heap_id_mask;
	compat_uint_t flags;
	compat_int_t handle;
};

struct compat_ion_custom_data {
	compat_uint_t cmd;
	compat_ulong_t arg;
};

struct compat_ion_sys_cache_sync_param {
	union {
		compat_int_t handle;
		compat_uptr_t kernel_handle;
	};
	compat_uptr_t va;
	compat_size_t size;
	compat_uint_t sync_type;
	compat_u64 iova;
};

struct compat_ion_sys_get_phys_param {
	union {
		compat_int_t handle;
		compat_uptr_t kernel_handle;
	};
	compat_uint_t phy_addr;
	compat_size_t len;
};

struct compat_ion_dma_param {
	union {
		compat_int_t handle;
		compat_uptr_t kernel_handle;
	};
	compat_uptr_t va;
	compat_size_t size;
	compat_uint_t dma_type;
	compat_uint_t dma_dir;
};

struct compat_ion_sys_client_name {
	char name[ION_MM_DBG_NAME_LEN];
};

struct compat_ion_sys_get_client_param {
	compat_uint_t client;
};

struct compat_ion_sys_data {
	compat_uint_t sys_cmd;
	union {
		struct compat_ion_sys_cache_sync_param cache_sync_param;
		struct compat_ion_sys_get_phys_param get_phys_param;
		struct compat_ion_sys_get_client_param get_client_param;
		struct compat_ion_sys_client_name client_name_param;
		struct compat_ion_dma_param dma_param;
	};
};

struct compat_ion_mm_config_buf_param {
	union {
		compat_int_t handle;
		compat_uptr_t kernel_handle;
	};
	compat_uint_t module_id;
	compat_uint_t security;
	compat_uint_t coherent;
	compat_uint_t reserve_iova_start;
	compat_uint_t reserve_iova_end;
};

struct compat_ion_mm_buf_debug_info {
	union {
		compat_int_t handle;
		compat_uptr_t kernel_handle;
	};
	char dbg_name[ION_MM_DBG_NAME_LEN];
	compat_uint_t value1;
	compat_uint_t value2;
	compat_uint_t value3;
	compat_uint_t value4;
};

struct compat_ion_mm_pool_info {
	compat_size_t len;
	compat_size_t align;
	compat_uint_t heap_id_mask;
	compat_uint_t flags;
	compat_int_t ret;
};

struct compat_ion_mm_get_iova_param {
	union {
		compat_int_t handle;
		compat_uptr_t kernel_handle;
	};
	compat_uint_t module_id;
	compat_uint_t security;
	compat_uint_t coherent;
	compat_uint_t reserve_iova_start;
	compat_uint_t reserve_iova_end;
	compat_u64 phy_addr;
	compat_size_t len;
};

struct compat_ion_mm_data {
	compat_uint_t mm_cmd;
	union {
		struct compat_ion_mm_config_buf_param config_buffer_param;
		struct compat_ion_mm_buf_debug_info buf_debug_info_param;
		struct compat_ion_mm_pool_info pool_info_param;
		struct compat_ion_mm_get_iova_param get_phys_param;
	};
};

#define COMPAT_MTK_ION_IOC_ALLOC \
	_IOWR('I', 0, struct compat_ion_allocation_data)
#define COMPAT_MTK_ION_IOC_CUSTOM \
	_IOWR('I', 6, struct compat_ion_custom_data)

static long compat_mtk_ion_sys(struct ion_client *client, void __user *arg)
{
	struct compat_ion_sys_data c;
	struct ion_sys_data data;
	long ret;

	if (copy_from_user(&c, arg, sizeof(c)))
		return -EFAULT;

	memset(&data, 0, sizeof(data));
	data.sys_cmd = c.sys_cmd;
	switch (c.sys_cmd) {
	case ION_SYS_CACHE_SYNC:
		data.cache_sync_param.handle = c.cache_sync_param.handle;
		data.cache_sync_param.va = compat_ptr(c.cache_sync_param.va);
		data.cache_sync_param.size = c.cache_sync_param.size;
		data.cache_sync_param.sync_type = c.cache_sync_param.sync_type;
		data.cache_sync_param.iova = c.cache_sync_param.iova;
		break;
	case ION_SYS_GET_PHYS:
		data.get_phys_param.handle = c.get_phys_param.handle;
		data.get_phys_param.phy_addr = c.get_phys_param.phy_addr;
		data.get_phys_param.len = c.get_phys_param.len;
		break;
	case ION_SYS_SET_CLIENT_NAME:
		memcpy(data.client_name_param.name, c.client_name_param.name,
		       ION_MM_DBG_NAME_LEN);
		break;
	case ION_SYS_DMA_OP:
		data.dma_param.handle = c.dma_param.handle;
		data.dma_param.va = compat_ptr(c.dma_param.va);
		data.dma_param.size = c.dma_param.size;
		data.dma_param.dma_type = c.dma_param.dma_type;
		data.dma_param.dma_dir = c.dma_param.dma_dir;
		break;
	}

	ret = mtk_ion_custom(client, ION_CMD_SYSTEM, &data, false);

	if (c.sys_cmd == ION_SYS_GET_PHYS) {
		c.get_phys_param.phy_addr = data.get_phys_param.phy_addr;
		c.get_phys_param.len = data.get_phys_param.len;
		if (copy_to_user(arg, &c, sizeof(c)))
			return -EFAULT;
	}
	return ret;
}

static long compat_mtk_ion_mm(struct ion_client *client, void __user *arg)
{
	struct compat_ion_mm_data c;
	struct ion_mm_data data;
	bool copy_back = false;
	long ret;

	if (copy_from_user(&c, arg, sizeof(c)))
		return -EFAULT;

	memset(&data, 0, sizeof(data));
	data.mm_cmd = c.mm_cmd;
	switch (c.mm_cmd) {
	case ION_MM_CONFIG_BUFFER:
	case ION_MM_CONFIG_BUFFER_EXT: {
		struct compat_ion_mm_config_buf_param *s =
			&c.config_buffer_param;
		struct ion_mm_config_buffer_param *d =
			&data.config_buffer_param;

		d->handle = s->handle;
		d->module_id = s->module_id;
		d->security = s->security;
		d->coherent = s->coherent;
		d->reserve_iova_start = s->reserve_iova_start;
		d->reserve_iova_end = s->reserve_iova_end;
		break;
	}
	case ION_MM_GET_IOVA:
	case ION_MM_GET_IOVA_EXT: {
		struct compat_ion_mm_get_iova_param *s = &c.get_phys_param;
		struct ion_mm_get_iova_param *d = &data.get_phys_param;

		d->handle = s->handle;
		d->module_id = s->module_id;
		d->security = s->security;
		d->coherent = s->coherent;
		d->reserve_iova_start = s->reserve_iova_start;
		d->reserve_iova_end = s->reserve_iova_end;
		d->phy_addr = s->phy_addr;
		d->len = s->len;
		break;
	}
	case ION_MM_SET_DEBUG_INFO:
	case ION_MM_GET_DEBUG_INFO: {
		struct compat_ion_mm_buf_debug_info *s =
			&c.buf_debug_info_param;
		struct ion_mm_buf_debug_info *d = &data.buf_debug_info_param;

		d->handle = s->handle;
		memcpy(d->dbg_name, s->dbg_name, ION_MM_DBG_NAME_LEN);
		d->value1 = s->value1;
		d->value2 = s->value2;
		d->value3 = s->value3;
		d->value4 = s->value4;
		break;
	}
	case ION_MM_ACQ_CACHE_POOL:
	case ION_MM_QRY_CACHE_POOL: {
		struct compat_ion_mm_pool_info *s = &c.pool_info_param;
		struct ion_mm_pool_info *d = &data.pool_info_param;

		d->len = s->len;
		d->align = s->align;
		d->heap_id_mask = s->heap_id_mask;
		d->flags = s->flags;
		d->ret = s->ret;
		break;
	}
	}

	ret = mtk_ion_custom(client, ION_CMD_MULTIMEDIA, &data, false);

	switch (c.mm_cmd) {
	case ION_MM_GET_IOVA:
	case ION_MM_GET_IOVA_EXT:
		c.get_phys_param.phy_addr = data.get_phys_param.phy_addr;
		c.get_phys_param.len = data.get_phys_param.len;
		copy_back = true;
		break;
	case ION_MM_GET_DEBUG_INFO: {
		struct compat_ion_mm_buf_debug_info *d =
			&c.buf_debug_info_param;
		struct ion_mm_buf_debug_info *s = &data.buf_debug_info_param;

		memcpy(d->dbg_name, s->dbg_name, ION_MM_DBG_NAME_LEN);
		d->value1 = s->value1;
		d->value2 = s->value2;
		d->value3 = s->value3;
		d->value4 = s->value4;
		copy_back = !ret;
		break;
	}
	case ION_MM_QRY_CACHE_POOL:
		c.pool_info_param.ret = data.pool_info_param.ret;
		copy_back = true;
		break;
	}

	if (copy_back && copy_to_user(arg, &c, sizeof(c)))
		return -EFAULT;
	return ret;
}

/* returns -ENOIOCTLCMD for what is not a 4.14 ioctl */
long mtk_ion_compat_ioctl(struct file *file, unsigned int cmd,
			  unsigned long arg)
{
	struct ion_client *client = file->private_data;
	void __user *uarg = compat_ptr(arg);

	switch (cmd) {
	case COMPAT_MTK_ION_IOC_ALLOC: {
		struct compat_ion_allocation_data data;
		int id;

		if (copy_from_user(&data, uarg, sizeof(data)))
			return -EFAULT;
		id = mtk_ion_user_alloc(client, data.len, data.align,
					data.heap_id_mask, data.flags);
		if (id < 0)
			return id;
		data.handle = id;
		if (copy_to_user(uarg, &data, sizeof(data))) {
			mtk_ion_user_free(client, id);
			return -EFAULT;
		}
		return 0;
	}
	case COMPAT_MTK_ION_IOC_CUSTOM: {
		struct compat_ion_custom_data data;

		if (copy_from_user(&data, uarg, sizeof(data)))
			return -EFAULT;
		switch (data.cmd) {
		case ION_CMD_SYSTEM:
			return compat_mtk_ion_sys(client, compat_ptr(data.arg));
		case ION_CMD_MULTIMEDIA:
			return compat_mtk_ion_mm(client, compat_ptr(data.arg));
		case ION_CMD_MULTIMEDIA_SEC:
			return 0;
		default:
			return -ENOTTY;
		}
	}
	/* the same layout for 32 and 64 bit */
	case MTK_ION_IOC_FREE:
	case MTK_ION_IOC_MAP:
	case MTK_ION_IOC_SHARE:
	case MTK_ION_IOC_IMPORT:
	case MTK_ION_IOC_SYNC:
		return mtk_ion_ioctl(file, cmd, (unsigned long)uarg);
	default:
		return -ENOIOCTLCMD;
	}
}
#endif /* CONFIG_COMPAT */
