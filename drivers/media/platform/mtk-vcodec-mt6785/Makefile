# SPDX-License-Identifier: GPL-2.0
# MediaTek vendor codec (MT6785), talks to the userspace vpud through mtk-vcu.
obj-$(CONFIG_VIDEO_MEDIATEK_VCODEC) += mtk-vcodec-dec.o mtk-vcodec-enc.o \
				       mtk-vcodec-common.o mt6785/vcodec_dvfs.o \
				       mt6785/vcodec_bw.o

mtk-vcodec-dec-y := mtk_vcodec_dec_drv.o vdec_drv_if.o mtk_vcodec_dec.o \
		mt6785/mtk_vcodec_dec_pm.o vdec/vdec_common_if.o vdec_vcu_if.o

mtk-vcodec-enc-y := mtk_vcodec_enc.o mtk_vcodec_enc_drv.o venc_drv_if.o \
		mt6785/mtk_vcodec_enc_pm.o venc/venc_common_if.o venc_vcu_if.o

mtk-vcodec-common-y := mt6785/mtk_vcodec_intr.o mtk_vcodec_util.o

ccflags-y += -I$(srctree)/drivers/media/platform/mtk-vcu
ccflags-y += -I$(srctree)/drivers/media/platform/mtk-vcodec-mt6785
ccflags-y += -I$(srctree)/drivers/media/platform/mtk-vcodec-mt6785/mt6785
ccflags-y += -I$(srctree)/drivers/media/platform/mtk-videobuf
ccflags-y += -I$(srctree)/drivers/misc/mediatek/smi
ccflags-y += -I$(srctree)/drivers/misc/mediatek/smi/mt6785
ccflags-y += -I$(srctree)/drivers/misc/mediatek/smi/variant
ccflags-y += -I$(srctree)/drivers/misc/mediatek/base/power/qos/mt6785
ccflags-y += -I$(srctree)/drivers/misc/mediatek/include/mt-plat
ccflags-y += -I$(srctree)/drivers/misc/mediatek/include/mt-plat/mt6785/include
ccflags-y += -I$(srctree)/drivers/iommu
ccflags-y += -I$(srctree)/arch/arm
ccflags-y += -I$(srctree)/drivers/misc/mediatek/mmdvfs
ccflags-y += -I$(srctree)/drivers/misc/mediatek/base/power/slbc
ccflags-y += -I$(srctree)/drivers/staging/android/ion
ccflags-y += -I$(srctree)/drivers/staging/android/ion/mtk
ccflags-y += -I$(srctree)/drivers/misc/mediatek/cmdq
