# SPDX-License-Identifier: GPL-2.0-only
#
# Makefile for the Novatek NT36xxx touchscreen driver.
#

ccflags-y += $(call cc-disable-warning, missing-prototypes)

obj-$(CONFIG_TOUCHSCREEN_NT36XXX_I2C) += nt36xxx-i2c.o
nt36xxx-i2c-y := nt36xxx.o nt36xxx_fw_update.o nt36xxx_ext_proc.o nt36xxx_mp_ctrlram.o
