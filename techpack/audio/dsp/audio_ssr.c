// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2016, The Linux Foundation. All rights reserved.
 */

#include <linux/module.h>
#include <linux/slab.h>
#include <linux/remoteproc/qcom_rproc.h>
#include <soc/qcom/subsystem_restart.h>
#include <soc/qcom/subsystem_notif.h>
#include "audio_ssr.h"

#if IS_ENABLED(CONFIG_MSM_SUBSYSTEM_RESTART)
static char *audio_ssr_domains[] = {
	"adsp",
	"modem"
};
#elif IS_ENABLED(CONFIG_QCOM_RPROC_COMMON)
static const char * const audio_rproc_ssr_domains[] = {
	[AUDIO_SSR_DOMAIN_ADSP] = "lpass",
	[AUDIO_SSR_DOMAIN_MODEM] = "mpss",
};

struct audio_ssr_qcom_handle {
	void *rproc_handle;
	struct notifier_block nb;
	struct notifier_block *client_nb;
};

static int audio_ssr_qcom_cb(struct notifier_block *nb,
			     unsigned long event, void *data)
{
	struct audio_ssr_qcom_handle *h =
		container_of(nb, struct audio_ssr_qcom_handle, nb);
	unsigned long mapped;

	switch (event) {
	case QCOM_SSR_BEFORE_SHUTDOWN:
		mapped = SUBSYS_BEFORE_SHUTDOWN;
		break;
	case QCOM_SSR_AFTER_SHUTDOWN:
		mapped = SUBSYS_AFTER_SHUTDOWN;
		break;
	case QCOM_SSR_BEFORE_POWERUP:
		mapped = SUBSYS_BEFORE_POWERUP;
		break;
	case QCOM_SSR_AFTER_POWERUP:
		mapped = SUBSYS_AFTER_POWERUP;
		break;
	default:
		return NOTIFY_DONE;
	}

	return h->client_nb->notifier_call(h->client_nb, mapped, data);
}
#endif

/**
 * audio_ssr_register -
 *        register to SSR framework
 *
 * @domain_id: Domain ID to register with
 * @nb: notifier block
 *
 * Returns handle pointer on success or error PTR on failure
 */
void *audio_ssr_register(int domain_id, struct notifier_block *nb)
{
	if ((domain_id < 0) ||
	    (domain_id >= AUDIO_SSR_DOMAIN_MAX)) {
		pr_err("%s: Invalid service ID %d\n", __func__, domain_id);
		return ERR_PTR(-EINVAL);
	}

#if IS_ENABLED(CONFIG_MSM_SUBSYSTEM_RESTART)
	return subsys_notif_register_notifier(
		audio_ssr_domains[domain_id], nb);
#elif IS_ENABLED(CONFIG_QCOM_RPROC_COMMON)
	{
		struct audio_ssr_qcom_handle *h;
		void *rproc_handle;

		if (!nb)
			return ERR_PTR(-EINVAL);

		h = kzalloc(sizeof(*h), GFP_KERNEL);
		if (!h)
			return ERR_PTR(-ENOMEM);

		h->client_nb = nb;
		h->nb.notifier_call = audio_ssr_qcom_cb;
		h->nb.priority = nb->priority;

		rproc_handle = qcom_register_ssr_notifier(
			audio_rproc_ssr_domains[domain_id], &h->nb);
		if (IS_ERR_OR_NULL(rproc_handle)) {
			kfree(h);
			return rproc_handle ? rproc_handle : ERR_PTR(-EINVAL);
		}

		h->rproc_handle = rproc_handle;
		return h;
	}
#else
	return subsys_notif_register_notifier(NULL, nb);
#endif
}
EXPORT_SYMBOL(audio_ssr_register);

/**
 * audio_ssr_deregister -
 *        Deregister handle from SSR framework
 *
 * @handle: SSR handle
 * @nb: notifier block
 *
 * Returns 0 on success or error on failure
 */
int audio_ssr_deregister(void *handle, struct notifier_block *nb)
{
#if IS_ENABLED(CONFIG_MSM_SUBSYSTEM_RESTART)
	return subsys_notif_unregister_notifier(handle, nb);
#elif IS_ENABLED(CONFIG_QCOM_RPROC_COMMON)
	{
		struct audio_ssr_qcom_handle *h = handle;
		int ret;

		if (IS_ERR_OR_NULL(h))
			return -EINVAL;

		ret = qcom_unregister_ssr_notifier(h->rproc_handle, &h->nb);
		kfree(h);
		return ret;
	}
#else
	return subsys_notif_unregister_notifier(handle, nb);
#endif
}
EXPORT_SYMBOL(audio_ssr_deregister);

bool audio_ssr_is_running(int domain_id)
{
	if ((domain_id < 0) || (domain_id >= AUDIO_SSR_DOMAIN_MAX))
		return false;

#if !IS_ENABLED(CONFIG_MSM_SUBSYSTEM_RESTART) && IS_ENABLED(CONFIG_QCOM_RPROC_COMMON)
	return qcom_ssr_is_running(audio_rproc_ssr_domains[domain_id]);
#else
	return false;
#endif
}
EXPORT_SYMBOL(audio_ssr_is_running);
