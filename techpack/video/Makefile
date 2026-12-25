# SPDX-License-Identifier: GPL-2.0-only
export UBSAN_SANITIZE := n
subdir-ccflags-y += -Wno-missing-prototypes -Wno-implicit-fallthrough -Wno-array-bounds
ccflags-y += -I$(srctree)/techpack/video/

obj-$(CONFIG_MSM_VIDC_3X_V4L2) += msm_vidc_3x.o
msm_vidc_3x-y := \
	msm_v4l2_vidc.o \
	msm_vidc_common.o \
	msm_vidc.o \
	msm_vdec.o \
	msm_venc.o \
	msm_smem.o \
	msm_vidc_debug.o \
	msm_vidc_res_parse.o \
	venus_hfi.o \
	hfi_response_handler.o \
	hfi_packetization.o \
	vidc_hfi.o \
	venus_boot.o \
	msm_vidc_dcvs.o

msm_vidc_3x-$(CONFIG_MSM_VIDC_3X_GOVERNORS) += \
	governors/msm_vidc_dyn_gov.o \
	governors/msm_vidc_table_gov.o

obj-$(CONFIG_MSM_VIDC_3X_VMEM) += vmem/
