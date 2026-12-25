# SPDX-License-Identifier: GPL-2.0-only
export UBSAN_SANITIZE := n
subdir-ccflags-y += -Wno-missing-prototypes -Wno-implicit-fallthrough
ccflags-y += -I$(srctree)/techpack/camera
ccflags-y += -I$(srctree)/techpack/camera/sensor
ccflags-y += -I$(srctree)/techpack/camera/codecs
ccflags-y += -I$(srctree)/techpack/camera/isp
ccflags-y += -I$(srctree)/techpack/camera/pproc
ccflags-y += -I$(srctree)/techpack/camera/msm_vb2
ccflags-y += -I$(srctree)/techpack/camera/camera
ccflags-y += -I$(srctree)/techpack/camera/jpeg_10
ccflags-y += -I$(srctree)/techpack/camera/jpeg_dma
ccflags-y += -I$(srctree)/techpack/camera/fd
ccflags-y += -I$(srctree)/techpack/camera/common

obj-$(CONFIG_MSMB_CAMERA) += common/
obj-$(CONFIG_MSMB_CAMERA) += msm.o
obj-$(CONFIG_MSMB_CAMERA) += camera/
obj-$(CONFIG_MSMB_CAMERA) += msm_vb2/
obj-$(CONFIG_MSMB_CAMERA) += sensor/
obj-$(CONFIG_MSMB_CAMERA) += pproc/
obj-$(CONFIG_MSMB_CAMERA) += isp/
obj-$(CONFIG_MSMB_CAMERA) += ispif/
obj-$(CONFIG_MSMB_JPEG) += jpeg_10/
obj-$(CONFIG_MSM_JPEGDMA) += jpeg_dma/
obj-$(CONFIG_MSMB_CAMERA) += msm_buf_mgr/
obj-$(CONFIG_MSM_FD) += fd/
