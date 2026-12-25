/*
 *  USB analog headset driver
 *
 *  Copyright (c) 2016 WangNannan <wangnannan@xiaomi.com>
 *  Copyright (C) 2017 XiaoMi, Inc.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 */

#include <linux/delay.h>
#include <linux/platform_device.h>
#include <linux/err.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/gpio.h>
#include <linux/notifier.h>
#include <linux/usb/tcpm.h>
#include <linux/regulator/consumer.h>
#include <linux/of.h>
#include <linux/of_gpio.h>
#include <dt-bindings/gpio/gpio.h>
#include <asoc/msm-cdc-pinctrl.h>
#include <soc/qcom/socinfo.h>
#include "usb-headset.h"

struct usb_headset {
	struct notifier_block typec_notifier;
	struct work_struct switch_work;
	bool attached;

	int asel_gpio;
	bool asel_active_low;
	int hsdet_gpio;
	bool hsdet_active_low;
	struct device_node *us_euro_en_gpio_p;
};

static struct usb_headset *usb_hs;

static void usbhs_select(struct usb_headset *usbhs, bool audio)
{
	if (gpio_is_valid(usbhs->asel_gpio)) {
		if (audio)
			gpio_set_value(usbhs->asel_gpio, usbhs->asel_active_low ? 0 : 1);
		else
			gpio_set_value(usbhs->asel_gpio, usbhs->asel_active_low ? 1 : 0);
	}
}

static void usbhs_detect(struct usb_headset *usbhs, bool inserted)
{
	if (gpio_is_valid(usbhs->hsdet_gpio)) {
		if (inserted)
			gpio_set_value(usbhs->hsdet_gpio, usbhs->hsdet_active_low ? 0 : 1);
		else
			gpio_set_value(usbhs->hsdet_gpio, usbhs->hsdet_active_low ? 1 : 0);
	}
}

static void usbhs_switch_state(struct usb_headset *usbhs)
{
	if (usbhs->attached) {
		pr_debug("%s: Switch to state AUDIO\n", __func__);
		if (usbhs->us_euro_en_gpio_p)
			msm_cdc_pinctrl_select_active_state(usbhs->us_euro_en_gpio_p);
		if (!of_machine_is_compatible("xiaomi,sagit"))
			msleep(200);
		usbhs_select(usbhs, true);
		usbhs_detect(usbhs, true);
	} else {
		pr_debug("%s: Switch to state USB\n", __func__);
		usbhs_detect(usbhs, false);
		if (usbhs->us_euro_en_gpio_p)
			msm_cdc_pinctrl_select_sleep_state(usbhs->us_euro_en_gpio_p);
		usbhs_select(usbhs, false);
	}
}

static void usbhs_switch_work(struct work_struct *work)
{
	struct usb_headset *usbhs = container_of(work, struct usb_headset, switch_work);

	pr_debug("%s: Switch state to %d\n", __func__, usbhs->attached);
	usbhs_switch_state(usbhs);
}

static int usbhs_typec_audio_event(struct notifier_block *nb,
				   unsigned long event, void *ptr)
{
	struct usb_headset *usbhs = container_of(nb, struct usb_headset, typec_notifier);
	bool attached = !!event;

	if (usbhs->attached == attached)
		return NOTIFY_DONE;

	usbhs->attached = attached;
	schedule_work(&usbhs->switch_work);

	return NOTIFY_OK;
}

static int usbhs_get_named_gpio_flags(struct device_node *np,
				      const char *prop, bool *active_low)
{
	struct of_phandle_args args;
	int gpio = of_get_named_gpio(np, prop, 0);

	*active_low = false;
	if (gpio >= 0 &&
	    !of_parse_phandle_with_args(np, prop, "#gpio-cells", 0, &args)) {
		if (args.args_count >= 2 && (args.args[1] & GPIO_ACTIVE_LOW))
			*active_low = true;
		of_node_put(args.np);
	}
	return gpio;
}

static int usbhs_parse_dt(struct device *dev, struct usb_headset *usbhs)
{
	struct device_node *np = dev->of_node;

	usbhs->hsdet_gpio = usbhs_get_named_gpio_flags(np, "qcom,hsdet-gpio",
				&usbhs->hsdet_active_low);
	if (!gpio_is_valid(usbhs->hsdet_gpio))
		pr_debug("%s: Not get hsdet gpio\n", __func__);

	usbhs->asel_gpio = usbhs_get_named_gpio_flags(np, "qcom,asel-gpio",
					&usbhs->asel_active_low);
	if (of_machine_is_compatible("xiaomi,chiron")) {
		int p1_gpio = usbhs_get_named_gpio_flags(np, "qcom,asel-p1-gpio",
						      &usbhs->asel_active_low);
		if (gpio_is_valid(p1_gpio))
			usbhs->asel_gpio = p1_gpio;
	}

	pr_debug("%s: audio select gpio is %d\n", __func__, usbhs->asel_gpio);
	if (!gpio_is_valid(usbhs->asel_gpio))
		pr_debug("%s: Not get ASEL gpio\n", __func__);

	usbhs->us_euro_en_gpio_p = of_parse_phandle(np,
					"qcom,us-euro-switch-en-gpio", 0);
	if (!usbhs->us_euro_en_gpio_p)
		pr_debug("%s: property %s not detected in node %s\n", __func__,
			 "qcom,us-euro-switch-en-gpio", np->full_name);

	return 0;
}

int usbhs_init(struct platform_device *pdev)
{
	int ret = 0;
	struct usb_headset *usbhs;

	if (!pdev->dev.of_node) {
		pr_err("%s: Invalid platform data!\n", __func__);
		return -EINVAL;
	}

	usbhs = devm_kzalloc(&pdev->dev,
			sizeof(struct usb_headset), GFP_KERNEL);
	if (!usbhs)
		return -ENOMEM;

	ret = usbhs_parse_dt(&pdev->dev, usbhs);
	if (ret < 0)
		goto err_free_usbhs;

	if (gpio_is_valid(usbhs->asel_gpio)) {
		ret = gpio_request_one(usbhs->asel_gpio,
			usbhs->asel_active_low ? GPIOF_OUT_INIT_HIGH : GPIOF_OUT_INIT_LOW,
			"usb_asel");
		if (ret < 0) {
			pr_err("%s: Unable to request asel gpio %d\n", __func__,
					usbhs->asel_gpio);
			goto err_put_node;
		}
	}

	if (gpio_is_valid(usbhs->hsdet_gpio)) {
		ret = gpio_request_one(usbhs->hsdet_gpio,
			usbhs->hsdet_active_low ? GPIOF_OUT_INIT_HIGH : GPIOF_OUT_INIT_LOW,
			"headset_detect");
		if (ret < 0) {
			pr_err("%s: Unable to request hsdet gpio %d\n", __func__,
					usbhs->hsdet_gpio);
			goto err_free_asel;
		}
	}

	if (usbhs->us_euro_en_gpio_p)
		msm_cdc_pinctrl_select_sleep_state(usbhs->us_euro_en_gpio_p);

	INIT_WORK(&usbhs->switch_work, usbhs_switch_work);
	usbhs->typec_notifier.notifier_call = usbhs_typec_audio_event;
	ret = tcpm_audio_acc_register_notifier(&usbhs->typec_notifier);
	if (ret < 0) {
		pr_err("%s: Failed to register Type-C audio notifier: %d\n",
		       __func__, ret);
		goto err_free_hsdet;
	}

	/* Sync initial Type-C analog audio accessory state */
	usbhs->attached = tcpm_audio_acc_is_attached();
	usbhs_switch_state(usbhs);

	usb_hs = usbhs;
	pr_info("%s: succeeded (attached=%d)\n", __func__, usbhs->attached);

	return 0;

err_free_hsdet:
	if (gpio_is_valid(usbhs->hsdet_gpio))
		gpio_free(usbhs->hsdet_gpio);
err_free_asel:
	if (gpio_is_valid(usbhs->asel_gpio))
		gpio_free(usbhs->asel_gpio);
err_put_node:
	of_node_put(usbhs->us_euro_en_gpio_p);
err_free_usbhs:
	devm_kfree(&pdev->dev, usbhs);

	return ret;
}
EXPORT_SYMBOL(usbhs_init);

void usbhs_deinit(void)
{
	struct usb_headset *usbhs = usb_hs;

	if (!usbhs)
		return;

	usb_hs = NULL;
	tcpm_audio_acc_unregister_notifier(&usbhs->typec_notifier);
	cancel_work_sync(&usbhs->switch_work);
	if (gpio_is_valid(usbhs->asel_gpio))
		gpio_free(usbhs->asel_gpio);
	if (gpio_is_valid(usbhs->hsdet_gpio))
		gpio_free(usbhs->hsdet_gpio);
	of_node_put(usbhs->us_euro_en_gpio_p);
}
EXPORT_SYMBOL(usbhs_deinit);

MODULE_DESCRIPTION("USB Analog headset module");
MODULE_LICENSE("GPL");
