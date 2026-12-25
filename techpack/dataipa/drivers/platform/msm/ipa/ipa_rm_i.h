/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (c) 2013-2019, The Linux Foundation. All rights reserved.
 */

#ifndef _IPA_RM_I_H_
#define _IPA_RM_I_H_

#include <linux/workqueue.h>
#include <linux/ipa.h>
#include "ipa_rm_resource.h"
#include "ipa_common_i.h"

#define IPA_RM_DRV_NAME "ipa_rm"

#ifdef CONFIG_IPA
bool ipa2_is_active(void);
void *ipa2_get_ipc_logbuf(void);
void *ipa2_get_ipc_logbuf_low(void);
int ipa2_inc_client_enable_clks_no_block(
	struct ipa_active_client_logging_info *id);
int ipa2_suspend_resource_no_block(enum ipa_rm_resource_name resource);
int ipa2_resume_resource(enum ipa_rm_resource_name resource);
int ipa2_suspend_resource_sync(enum ipa_rm_resource_name resource);
int ipa2_set_required_perf_profile(enum ipa_voltage_level floor_voltage,
	u32 bandwidth_mbps);

static inline void *ipa_rm_get_ipc_logbuf(void)
{
	return ipa2_is_active() ? ipa2_get_ipc_logbuf() : ipa3_get_ipc_logbuf();
}

static inline void *ipa_rm_get_ipc_logbuf_low(void)
{
	return ipa2_is_active() ? ipa2_get_ipc_logbuf_low() :
		ipa3_get_ipc_logbuf_low();
}

static inline int ipa_rm_inc_client_enable_clks_no_block(
	struct ipa_active_client_logging_info *id)
{
	return ipa2_is_active() ? ipa2_inc_client_enable_clks_no_block(id) :
		ipa3_inc_client_enable_clks_no_block(id);
}

static inline int ipa_rm_suspend_resource_no_block(
	enum ipa_rm_resource_name resource)
{
	return ipa2_is_active() ? ipa2_suspend_resource_no_block(resource) :
		ipa3_suspend_resource_no_block(resource);
}

static inline int ipa_rm_resume_resource(enum ipa_rm_resource_name resource)
{
	return ipa2_is_active() ? ipa2_resume_resource(resource) :
		ipa3_resume_resource(resource);
}

static inline int ipa_rm_suspend_resource_sync(
	enum ipa_rm_resource_name resource)
{
	return ipa2_is_active() ? ipa2_suspend_resource_sync(resource) :
		ipa3_suspend_resource_sync(resource);
}

static inline int ipa_rm_set_required_perf_profile(
	enum ipa_voltage_level floor_voltage, u32 bandwidth_mbps)
{
	return ipa2_is_active() ?
		ipa2_set_required_perf_profile(floor_voltage, bandwidth_mbps) :
		ipa3_set_required_perf_profile(floor_voltage, bandwidth_mbps);
}
#else
#define ipa_rm_get_ipc_logbuf ipa3_get_ipc_logbuf
#define ipa_rm_get_ipc_logbuf_low ipa3_get_ipc_logbuf_low
#define ipa_rm_inc_client_enable_clks_no_block ipa3_inc_client_enable_clks_no_block
#define ipa_rm_suspend_resource_no_block ipa3_suspend_resource_no_block
#define ipa_rm_resume_resource ipa3_resume_resource
#define ipa_rm_suspend_resource_sync ipa3_suspend_resource_sync
#define ipa_rm_set_required_perf_profile ipa3_set_required_perf_profile
#endif

#define IPA_RM_DBG_LOW(fmt, args...) \
	do { \
		pr_debug(IPA_RM_DRV_NAME " %s:%d " fmt, __func__, __LINE__, \
			## args); \
		IPA_IPC_LOGGING(ipa_rm_get_ipc_logbuf_low(), \
			IPA_RM_DRV_NAME " %s:%d " fmt, ## args); \
	} while (0)
#define IPA_RM_DBG(fmt, args...) \
	do { \
		pr_debug(IPA_RM_DRV_NAME " %s:%d " fmt, __func__, __LINE__, \
			## args); \
		IPA_IPC_LOGGING(ipa_rm_get_ipc_logbuf(), \
			IPA_RM_DRV_NAME " %s:%d " fmt, ## args); \
		IPA_IPC_LOGGING(ipa_rm_get_ipc_logbuf_low(), \
			IPA_RM_DRV_NAME " %s:%d " fmt, ## args); \
	} while (0)

#define IPA_RM_ERR(fmt, args...) \
	do { \
		pr_err(IPA_RM_DRV_NAME " %s:%d " fmt, __func__, __LINE__, \
			## args); \
		IPA_IPC_LOGGING(ipa_rm_get_ipc_logbuf(), \
			IPA_RM_DRV_NAME " %s:%d " fmt, ## args); \
		IPA_IPC_LOGGING(ipa_rm_get_ipc_logbuf_low(), \
			IPA_RM_DRV_NAME " %s:%d " fmt, ## args); \
	} while (0)

#define IPA_RM_RESORCE_IS_PROD(x) \
	(x < IPA_RM_RESOURCE_MAX && (x & 0x1) == 0)
#define IPA_RM_RESORCE_IS_CONS(x) \
	(x < IPA_RM_RESOURCE_MAX && (x & 0x1) == 1)
#define IPA_RM_INDEX_INVALID	(-1)
#define IPA_RM_RELEASE_DELAY_IN_MSEC 1000

int ipa_rm_prod_index(enum ipa_rm_resource_name resource_name);
int ipa_rm_cons_index(enum ipa_rm_resource_name resource_name);

/**
 * struct ipa_rm_delayed_release_work_type - IPA RM delayed resource release
 *				work type
 * @delayed_work: work struct
 * @ipa_rm_resource_name: name of the resource on which this work should be done
 * @needed_bw: bandwidth required for resource in Mbps
 * @dec_usage_count: decrease usage count on release ?
 */
struct ipa_rm_delayed_release_work_type {
	struct delayed_work		work;
	enum ipa_rm_resource_name	resource_name;
	u32				needed_bw;
	bool				dec_usage_count;

};

/**
 * enum ipa_rm_wq_cmd - workqueue commands
 */
enum ipa_rm_wq_cmd {
	IPA_RM_WQ_NOTIFY_PROD,
	IPA_RM_WQ_NOTIFY_CONS,
	IPA_RM_WQ_RESOURCE_CB
};

/**
 * struct ipa_rm_wq_work_type - IPA RM worqueue specific
 *				work type
 * @work: work struct
 * @wq_cmd: command that should be processed in workqueue context
 * @resource_name: name of the resource on which this work
 *			should be done
 * @dep_graph: data structure to search for resource if exists
 * @event: event to notify
 * @notify_registered_only: notify only clients registered by
 *	ipa_rm_register()
 */
struct ipa_rm_wq_work_type {
	struct work_struct		work;
	enum ipa_rm_wq_cmd		wq_cmd;
	enum ipa_rm_resource_name	resource_name;
	enum ipa_rm_event		event;
	bool				notify_registered_only;
};

/**
 * struct ipa_rm_wq_suspend_resume_work_type - IPA RM worqueue resume or
 *				suspend work type
 * @work: work struct
 * @resource_name: name of the resource on which this work
 *			should be done
 * @prev_state:
 * @needed_bw:
 */
struct ipa_rm_wq_suspend_resume_work_type {
	struct work_struct		work;
	enum ipa_rm_resource_name	resource_name;
	enum ipa_rm_resource_state	prev_state;
	u32				needed_bw;
	bool				inc_usage_count;

};

int ipa_rm_wq_send_cmd(enum ipa_rm_wq_cmd wq_cmd,
		enum ipa_rm_resource_name resource_name,
		enum ipa_rm_event event,
		bool notify_registered_only);

int ipa_rm_wq_send_resume_cmd(enum ipa_rm_resource_name resource_name,
		enum ipa_rm_resource_state prev_state,
		u32 needed_bw,
		bool inc_usage_count);

int ipa_rm_wq_send_suspend_cmd(enum ipa_rm_resource_name resource_name,
		enum ipa_rm_resource_state prev_state,
		u32 needed_bw);

int ipa_rm_initialize(void);

int ipa_rm_stat(char *buf, int size);

const char *ipa_rm_resource_str(enum ipa_rm_resource_name resource_name);

void ipa_rm_perf_profile_change(enum ipa_rm_resource_name resource_name);

int ipa_rm_request_resource_with_timer(enum ipa_rm_resource_name resource_name);

void delayed_release_work_func(struct work_struct *work);

int ipa_rm_add_dependency_from_ioctl(enum ipa_rm_resource_name resource_name,
	enum ipa_rm_resource_name depends_on_name);

int ipa_rm_add_dependency_sync_from_ioctl(
	enum ipa_rm_resource_name resource_name,
	enum ipa_rm_resource_name depends_on_name);

int ipa_rm_delete_dependency_from_ioctl(enum ipa_rm_resource_name resource_name,
	enum ipa_rm_resource_name depends_on_name);

void ipa_rm_exit(void);

#endif /* _IPA_RM_I_H_ */
