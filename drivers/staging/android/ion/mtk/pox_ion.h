/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Internal interface of the MediaTek 4.14 ION port:
 *   cameraisp/pox_ion.c	clients, handles and the MediaTek commands
 *   ion/mtk/pox_ion_heaps.c	the MediaTek heaps
 *   ion/mtk/pox_ion_user.c	the /dev/ion 4.14 ioctls, native and compat
 */
#ifndef _POX_ION_H
#define _POX_ION_H

#include <linux/ioctl.h>
#include <linux/mutex.h>
#include <linux/sizes.h>
#include <linux/types.h>

struct ion_buffer;
struct ion_client;
struct dma_buf;

/* 4.14 limit on one buffer */
#define POX_ION_MAX_ALLOC	SZ_1G
#define POX_ION_DBG_NAME_LEN	48
#define POX_ION_DOMAINS		2

/* what M4U needs to know about a buffer, and the addresses it got */
struct pox_ion_info {
	struct mutex lock;
	int module_id;
	int fix_module_id;
	unsigned int security;
	unsigned int coherent;
	unsigned int iova_start[POX_ION_DOMAINS];
	unsigned int iova_end[POX_ION_DOMAINS];
	unsigned int mva[POX_ION_DOMAINS];
	unsigned int fix_mva[POX_ION_DOMAINS];
	int port[POX_ION_DOMAINS];
	int fix_port[POX_ION_DOMAINS];
	char dbg_name[POX_ION_DBG_NAME_LEN];
	unsigned int value[4];
};

/* heaps */
void pox_ion_info_init(struct pox_ion_info *info);
void pox_ion_info_unmap(struct pox_ion_info *info, size_t size);
struct pox_ion_info *pox_ion_buffer_info(struct ion_buffer *buffer);
bool pox_ion_buffer_secure(struct ion_buffer *buffer, u32 *sec_handle);
bool pox_ion_buffer_carveout(struct ion_buffer *buffer, phys_addr_t *pa);
void pox_ion_pool_acquire(size_t len);
size_t pox_ion_pool_bytes(void);

/* clients and handles, by user handle id */
struct ion_client *pox_ion_client_new(const char *name);
void pox_ion_client_free(struct ion_client *client);
int pox_ion_user_alloc(struct ion_client *client, size_t len, size_t align,
		       unsigned int heap_id_mask, unsigned int flags);
int pox_ion_user_free(struct ion_client *client, int id);
int pox_ion_user_share(struct ion_client *client, int id);
int pox_ion_user_import(struct ion_client *client, int fd);
int pox_ion_user_sync(int fd);
long pox_ion_custom(struct ion_client *client, unsigned int cmd, void *data,
		    bool from_kernel);

/*
 * The 4.14 UAPI (drivers/staging/android/uapi/ion.h there). It cannot be
 * included next to the 5.10 one, so it is repeated here under other names;
 * sizes and therefore ioctl numbers are the same.
 */
struct pox_ion_allocation_data {
	size_t len;
	size_t align;
	unsigned int heap_id_mask;
	unsigned int flags;
	int handle;
};

struct pox_ion_fd_data {
	int handle;
	int fd;
};

struct pox_ion_handle_data {
	int handle;
};

struct pox_ion_custom_data {
	unsigned int cmd;
	unsigned long arg;
};

#define POX_ION_IOC_ALLOC	_IOWR('I', 0, struct pox_ion_allocation_data)
#define POX_ION_IOC_FREE	_IOWR('I', 1, struct pox_ion_handle_data)
#define POX_ION_IOC_MAP		_IOWR('I', 2, struct pox_ion_fd_data)
#define POX_ION_IOC_SHARE	_IOWR('I', 4, struct pox_ion_fd_data)
#define POX_ION_IOC_IMPORT	_IOWR('I', 5, struct pox_ion_fd_data)
#define POX_ION_IOC_CUSTOM	_IOWR('I', 6, struct pox_ion_custom_data)
#define POX_ION_IOC_SYNC	_IOWR('I', 7, struct pox_ion_fd_data)

#endif /* _POX_ION_H */
