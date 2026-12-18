#
# Makefile for the Novatek NT36xxx touchscreen driver.
#

# Each configuration option enables a list of files.

obj-$(CONFIG_TOUCHSCREEN_NT36xxx_HOSTDL_SPI_G7) += nt36xxx.o nt36xxx_fw_update.o nt36xxx_ext_proc.o nt36xxx_mp_ctrlram_data.o nt36xxx_mp_ctrlram.o
ccflags-y += -include $(srctree)/drivers/misc/mediatek/include/mtk_vendor_compat.h
