# SPDX-License-Identifier: GPL-2.0
# The MediaTek 4.14 ION heaps and ioctls. The clients and handles they use are
# in drivers/misc/mediatek/cameraisp/ion_legacy.c.
ccflags-y += -I$(srctree)/drivers/staging/android/ion \
	-I$(srctree)/drivers/staging/android/ion/mtk \
	-I$(srctree)/drivers/misc/mediatek/m4u/mt6785 \
	-I$(srctree)/drivers/misc/mediatek/trusted_mem/public

obj-y += ion_legacy_heaps.o ion_legacy_user.o
