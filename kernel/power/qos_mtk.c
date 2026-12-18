// SPDX-License-Identifier: GPL-2.0
/*
 * The numbered PM QoS classes of 4.14 on top of the 5.10 constraint lists.
 * CPU latency goes to the 5.10 cpu_latency_qos interface; every other class
 * keeps its own list here, with the 4.14 default value and aggregation.
 */
#include <linux/export.h>
#include <linux/kernel.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/pm_qos.h>

struct mtk_qos_class {
	struct pm_qos_constraints c;
	struct blocking_notifier_head notifiers;
	/* 4.14 kept updates and their notifier calls in order per class */
	struct mutex lock;
};

static struct mtk_qos_class mtk_qos[PM_QOS_NUM_CLASSES];

#define MTK_QOS(cls, def, agg)						\
	[cls] = {							\
		.c = {							\
			.list = PLIST_HEAD_INIT(mtk_qos[cls].c.list),	\
			.target_value = (def),				\
			.default_value = (def),				\
			.no_constraint_value = (def),			\
			.type = (agg),					\
			.notifiers = &mtk_qos[cls].notifiers,		\
		},							\
		.notifiers = BLOCKING_NOTIFIER_INIT(mtk_qos[cls].notifiers), \
		.lock = __MUTEX_INITIALIZER(mtk_qos[cls].lock),		\
	}

static struct mtk_qos_class mtk_qos[PM_QOS_NUM_CLASSES] = {
	MTK_QOS(PM_QOS_NETWORK_LATENCY,
		PM_QOS_NETWORK_LAT_DEFAULT_VALUE, PM_QOS_MIN),
	MTK_QOS(PM_QOS_NETWORK_THROUGHPUT,
		PM_QOS_NETWORK_THROUGHPUT_DEFAULT_VALUE, PM_QOS_MAX),
	MTK_QOS(PM_QOS_MEMORY_BANDWIDTH,
		PM_QOS_MEMORY_BANDWIDTH_DEFAULT_VALUE, PM_QOS_SUM),
	MTK_QOS(PM_QOS_CPU_MEMORY_BANDWIDTH,
		PM_QOS_CPU_MEMORY_BANDWIDTH_DEFAULT_VALUE, PM_QOS_SUM),
	MTK_QOS(PM_QOS_GPU_MEMORY_BANDWIDTH,
		PM_QOS_GPU_MEMORY_BANDWIDTH_DEFAULT_VALUE, PM_QOS_SUM),
	MTK_QOS(PM_QOS_MM_MEMORY_BANDWIDTH,
		PM_QOS_MM_MEMORY_BANDWIDTH_DEFAULT_VALUE, PM_QOS_SUM),
	MTK_QOS(PM_QOS_MD_PERI_MEMORY_BANDWIDTH,
		PM_QOS_MD_PERI_MEMORY_BANDWIDTH_DEFAULT_VALUE, PM_QOS_SUM),
	MTK_QOS(PM_QOS_OTHER_MEMORY_BANDWIDTH,
		PM_QOS_OTHER_MEMORY_BANDWIDTH_DEFAULT_VALUE, PM_QOS_SUM),
	MTK_QOS(PM_QOS_MM0_BANDWIDTH_LIMITER,
		PM_QOS_MM_BANDWIDTH_LIMITER_DEFAULT_VALUE, PM_QOS_SUM),
	MTK_QOS(PM_QOS_MM1_BANDWIDTH_LIMITER,
		PM_QOS_MM_BANDWIDTH_LIMITER_DEFAULT_VALUE, PM_QOS_SUM),
	MTK_QOS(PM_QOS_DDR_OPP, PM_QOS_DDR_OPP_DEFAULT_VALUE, PM_QOS_MIN),
	MTK_QOS(PM_QOS_EMI_OPP, PM_QOS_EMI_OPP_DEFAULT_VALUE, PM_QOS_MIN),
	MTK_QOS(PM_QOS_VCORE_OPP, PM_QOS_VCORE_OPP_DEFAULT_VALUE, PM_QOS_MIN),
	MTK_QOS(PM_QOS_VCORE_DVFS_FIXED_OPP,
		PM_QOS_VCORE_DVFS_FIXED_OPP_DEFAULT_VALUE, PM_QOS_MIN),
	MTK_QOS(PM_QOS_SCP_VCORE_REQUEST,
		PM_QOS_SCP_VCORE_REQUEST_DEFAULT_VALUE, PM_QOS_MAX),
	MTK_QOS(PM_QOS_POWER_MODEL_DDR_REQUEST,
		PM_QOS_POWER_MODEL_DDR_REQUEST_DEFAULT_VALUE, PM_QOS_MAX),
	MTK_QOS(PM_QOS_POWER_MODEL_VCORE_REQUEST,
		PM_QOS_POWER_MODEL_VCORE_REQUEST_DEFAULT_VALUE, PM_QOS_MAX),
	MTK_QOS(PM_QOS_VCORE_DVFS_FORCE_OPP,
		PM_QOS_VCORE_DVFS_FORCE_OPP_DEFAULT_VALUE, PM_QOS_MIN),
	MTK_QOS(PM_QOS_DISP_FREQ, PM_QOS_MM_FREQ_DEFAULT_VALUE, PM_QOS_MAX),
	MTK_QOS(PM_QOS_MDP_FREQ, PM_QOS_MM_FREQ_DEFAULT_VALUE, PM_QOS_MAX),
	MTK_QOS(PM_QOS_VDEC_FREQ, PM_QOS_MM_FREQ_DEFAULT_VALUE, PM_QOS_MAX),
	MTK_QOS(PM_QOS_VENC_FREQ, PM_QOS_MM_FREQ_DEFAULT_VALUE, PM_QOS_MAX),
	MTK_QOS(PM_QOS_IMG_FREQ, PM_QOS_MM_FREQ_DEFAULT_VALUE, PM_QOS_MAX),
	MTK_QOS(PM_QOS_CAM_FREQ, PM_QOS_MM_FREQ_DEFAULT_VALUE, PM_QOS_MAX),
	MTK_QOS(PM_QOS_DPE_FREQ, PM_QOS_MM_FREQ_DEFAULT_VALUE, PM_QOS_MAX),
	MTK_QOS(PM_QOS_ISP_HRT_BANDWIDTH,
		PM_QOS_ISP_HRT_BANDWIDTH_DEFAULT_VALUE, PM_QOS_SUM),
	MTK_QOS(PM_QOS_APU_MEMORY_BANDWIDTH,
		PM_QOS_APU_MEMORY_BANDWIDTH_DEFAULT_VALUE, PM_QOS_SUM),
	MTK_QOS(PM_QOS_VVPU_OPP, PM_QOS_VVPU_OPP_DEFAULT_VALUE, PM_QOS_MIN),
};

/* classes with a list of their own: everything after CPU latency */
static struct mtk_qos_class *mtk_qos_of_class(int pm_qos_class)
{
	if (pm_qos_class <= PM_QOS_CPU_DMA_LATENCY ||
	    pm_qos_class >= PM_QOS_NUM_CLASSES)
		return NULL;

	return &mtk_qos[pm_qos_class];
}

static struct mtk_qos_class *mtk_qos_of_request(struct pm_qos_request *req)
{
	int i;

	for (i = PM_QOS_CPU_DMA_LATENCY + 1; i < PM_QOS_NUM_CLASSES; i++)
		if (req->qos == &mtk_qos[i].c)
			return &mtk_qos[i];

	return NULL;
}

int pm_qos_request_active(struct pm_qos_request *req)
{
	if (!req)
		return 0;

	return cpu_latency_qos_request_active(req) || mtk_qos_of_request(req);
}
EXPORT_SYMBOL_GPL(pm_qos_request_active);

void pm_qos_add_request(struct pm_qos_request *req, int pm_qos_class, s32 value)
{
	struct mtk_qos_class *q;

	if (!req)
		return;

	if (pm_qos_request_active(req)) {
		WARN(1, "%s called for already added request\n", __func__);
		return;
	}

	if (pm_qos_class == PM_QOS_CPU_DMA_LATENCY) {
		cpu_latency_qos_add_request(req, value);
		return;
	}

	q = mtk_qos_of_class(pm_qos_class);
	if (WARN_ON(!q))
		return;

	mutex_lock(&q->lock);
	req->qos = &q->c;
	pm_qos_update_target(&q->c, &req->node, PM_QOS_ADD_REQ, value);
	mutex_unlock(&q->lock);
}
EXPORT_SYMBOL_GPL(pm_qos_add_request);

void pm_qos_update_request(struct pm_qos_request *req, s32 new_value)
{
	struct mtk_qos_class *q;

	if (!req)
		return;

	if (cpu_latency_qos_request_active(req)) {
		cpu_latency_qos_update_request(req, new_value);
		return;
	}

	q = mtk_qos_of_request(req);
	if (!q) {
		WARN(1, "%s called for unknown object\n", __func__);
		return;
	}

	mutex_lock(&q->lock);
	if (new_value != req->node.prio)
		pm_qos_update_target(&q->c, &req->node, PM_QOS_UPDATE_REQ,
				     new_value);
	mutex_unlock(&q->lock);
}
EXPORT_SYMBOL_GPL(pm_qos_update_request);

void pm_qos_remove_request(struct pm_qos_request *req)
{
	struct mtk_qos_class *q;

	if (!req)
		return;

	if (cpu_latency_qos_request_active(req)) {
		cpu_latency_qos_remove_request(req);
		return;
	}

	q = mtk_qos_of_request(req);
	if (!q) {
		WARN(1, "%s called for unknown object\n", __func__);
		return;
	}

	mutex_lock(&q->lock);
	pm_qos_update_target(&q->c, &req->node, PM_QOS_REMOVE_REQ,
			     PM_QOS_DEFAULT_VALUE);
	memset(req, 0, sizeof(*req));
	mutex_unlock(&q->lock);
}
EXPORT_SYMBOL_GPL(pm_qos_remove_request);

int pm_qos_request(int pm_qos_class)
{
	struct mtk_qos_class *q;

	if (pm_qos_class == PM_QOS_CPU_DMA_LATENCY)
		return cpu_latency_qos_limit();

	q = mtk_qos_of_class(pm_qos_class);
	if (WARN_ON(!q))
		return 0;

	return pm_qos_read_value(&q->c);
}
EXPORT_SYMBOL_GPL(pm_qos_request);

/* 5.10 has no notifier chain for CPU latency; no vendor driver asks for one */
int pm_qos_add_notifier(int pm_qos_class, struct notifier_block *notifier)
{
	struct mtk_qos_class *q = mtk_qos_of_class(pm_qos_class);

	if (WARN_ON(!q))
		return -EINVAL;

	return blocking_notifier_chain_register(&q->notifiers, notifier);
}
EXPORT_SYMBOL_GPL(pm_qos_add_notifier);

int pm_qos_remove_notifier(int pm_qos_class, struct notifier_block *notifier)
{
	struct mtk_qos_class *q = mtk_qos_of_class(pm_qos_class);

	if (WARN_ON(!q))
		return -EINVAL;

	return blocking_notifier_chain_unregister(&q->notifiers, notifier);
}
EXPORT_SYMBOL_GPL(pm_qos_remove_notifier);
