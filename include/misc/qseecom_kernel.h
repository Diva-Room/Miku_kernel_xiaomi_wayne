/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (c) 2012-2021, The Linux Foundation. All rights reserved.
 */

#ifndef __QSEECOM_KERNEL_H_
#define __QSEECOM_KERNEL_H_

#include <linux/errno.h>
#include <linux/types.h>

#define QSEECOM_ALIGN_SIZE	0x40
#define QSEECOM_ALIGN_MASK	(QSEECOM_ALIGN_SIZE - 1)
#define QSEECOM_ALIGN(x)	\
	((x + QSEECOM_ALIGN_MASK) & (~QSEECOM_ALIGN_MASK))

/*
 * struct qseecom_handle -
 *      Handle to the qseecom device for kernel clients
 * @sbuf - shared buffer pointer
 * @sbuf_len - shared buffer size
 */
struct qseecom_handle {
	void *dev; /* in/out */
	unsigned char *sbuf; /* in/out */
	uint32_t sbuf_len; /* in/out */
};

#if IS_ENABLED(CONFIG_QSEECOM)
int qseecom_start_app(struct qseecom_handle **handle,
		      char *app_name, uint32_t size);
int qseecom_shutdown_app(struct qseecom_handle **handle);
int qseecom_send_command(struct qseecom_handle *handle, void *send_buf,
			 uint32_t sbuf_len, void *resp_buf, uint32_t rbuf_len);
int qseecom_set_bandwidth(struct qseecom_handle *handle, bool high);
#else
static inline int qseecom_start_app(struct qseecom_handle **handle,
				    char *app_name, uint32_t size)
{
	return -EOPNOTSUPP;
}

static inline int qseecom_shutdown_app(struct qseecom_handle **handle)
{
	return -EOPNOTSUPP;
}

static inline int qseecom_send_command(struct qseecom_handle *handle,
				       void *send_buf, uint32_t sbuf_len,
				       void *resp_buf, uint32_t rbuf_len)
{
	return -EOPNOTSUPP;
}

static inline int qseecom_set_bandwidth(struct qseecom_handle *handle,
					bool high)
{
	return -EOPNOTSUPP;
}
#endif

#endif /* __QSEECOM_KERNEL_H_ */
