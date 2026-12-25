/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (c) 2019, 2021, The Linux Foundation. All rights reserved.
 */

#ifndef __LINUX_PINCTRL_MSM_H__
#define __LINUX_PINCTRL_MSM_H__

#include <linux/errno.h>
#include <linux/types.h>

struct resource;

static inline int msm_qup_write(u32 mode, u32 val)
{
	return -ENODEV;
}

static inline int msm_qup_read(u32 mode)
{
	return -ENODEV;
}

static inline int msm_gpio_mpm_wake_set(unsigned int gpio, bool enable)
{
	return 0;
}

static inline bool msm_gpio_get_pin_address(unsigned int gpio,
					    struct resource *res)
{
	return false;
}

#endif /* __LINUX_PINCTRL_MSM_H__ */
