# SPDX-License-Identifier: GPL-2.0-only
ccflags-y += -I$(srctree)/techpack/camera
ccflags-y += -I$(srctree)/techpack/camera/common
ccflags-y += -I$(srctree)/techpack/camera/msm_vb2
ccflags-y += -I$(srctree)/techpack/camera/camera
ccflags-y += -I$(srctree)/techpack/camera/sensor/io
ccflags-y += -I$(srctree)/techpack/camera/sensor/cci
obj-$(CONFIG_MSMB_CAMERA) += cci/ io/ csiphy/ csid/ actuator/ eeprom/ ois/ flash/ ir_led/ ir_cut/
obj-$(CONFIG_MSMB_CAMERA) += laser_led/
obj-$(CONFIG_MSM_CAMERA_SENSOR) += msm_sensor_init.o msm_sensor_driver.o msm_sensor.o
