// SPDX-License-Identifier: GPL-2.0-only
/* Copyright (c) 2015-2016, 2018, 2020 The Linux Foundation. All rights reserved.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 and
 * only version 2 as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */

#define pr_fmt(fmt) "CAM-AHB %s:%d " fmt, __func__, __LINE__
#define TRUE   1
#include <linux/clk.h>
#include <linux/interconnect.h>
#include <linux/module.h>
#include <linux/msm-bus.h>
#include <linux/msm-bus-board.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/pm_domain.h>
#include <linux/pm_opp.h>
#include <linux/pm_runtime.h>
#include <dt-bindings/power/qcom-rpmpd.h>
#include "cam_hw_ops.h"

enum rpm_regulator_voltage_corner {
	RPM_REGULATOR_CORNER_NONE = 1,
	RPM_REGULATOR_CORNER_RETENTION,
	RPM_REGULATOR_CORNER_SVS_KRAIT,
	RPM_REGULATOR_CORNER_SVS_SOC,
	RPM_REGULATOR_CORNER_NORMAL,
	RPM_REGULATOR_CORNER_TURBO,
	RPM_REGULATOR_CORNER_SUPER_TURBO,
};

#ifdef CONFIG_CAM_AHB_DBG
#define CDBG(fmt, args...) pr_err(fmt, ##args)
#else
#define CDBG(fmt, args...) pr_debug(fmt, ##args)
#endif

struct cam_ahb_client {
	enum cam_ahb_clk_vote vote;
};

struct cam_bus_vector {
	const char *name;
};

struct cam_ahb_client_data {
	struct msm_bus_scale_pdata *pbus_data;
	u32 ahb_client;
	u32 ahb_clk_state;
	struct msm_bus_vectors *paths;
	struct msm_bus_paths *usecases;
	struct cam_bus_vector *vectors;
	u32 *votes;
	u32 cnt;
	u32 probe_done;
	struct cam_ahb_client clients[CAM_AHB_CLIENT_MAX];
	struct device *cx_dev;
	struct device *mx_dev;
	struct icc_path *ahb_icc;
	struct icc_path *vfe_icc;
	struct icc_path *cpp_icc;
	struct clk *ahb_clk;
	unsigned long cur_ahb_rate;
	bool ahb_clk_enabled;
	bool pd_active;
	unsigned int peak_clk_level;
	unsigned int cur_cx_level;
	unsigned int cur_mx_level;
};

static struct cam_ahb_client_data data;
static DEFINE_MUTEX(cam_ahb_lock);

static unsigned int cam_clk_rate_to_level(unsigned long rate)
{
	if (rate <= 120000000UL)
		return 0;
	if (rate <= 256000000UL)
		return RPM_SMD_LEVEL_SVS;
	if (rate <= 384000000UL)
		return RPM_SMD_LEVEL_SVS_PLUS;
	if (rate <= 480000000UL)
		return RPM_SMD_LEVEL_NOM;
	if (rate <= 540000000UL)
		return RPM_SMD_LEVEL_NOM_PLUS;
	return RPM_SMD_LEVEL_TURBO;
}

static unsigned int cam_ahb_vote_to_level(u32 vote)
{
	switch (vote) {
	case CAM_AHB_SVS_VOTE:
		return RPM_SMD_LEVEL_SVS;
	case CAM_AHB_NOMINAL_VOTE:
		return RPM_SMD_LEVEL_NOM;
	case CAM_AHB_TURBO_VOTE:
		return RPM_SMD_LEVEL_TURBO;
	case CAM_AHB_SUSPEND_VOTE:
	default:
		return 0;
	}
}

static unsigned long cam_cx_level_to_ahb_rate(unsigned int cx_level)
{
	if (cx_level >= RPM_SMD_LEVEL_NOM)
		return 80800000UL;
	if (cx_level >= RPM_SMD_LEVEL_SVS)
		return 40000000UL;
	return 19200000UL;
}

static void cam_apply_power_icc_votes_locked(u32 ahb_vote)
{
	unsigned int cx_level;
	unsigned int mx_level;
	unsigned long ahb_rate;
	u32 ahb_bw;
	bool vfe_on;
	bool cpp_on;

	cx_level = max(cam_ahb_vote_to_level(ahb_vote), data.peak_clk_level);
	mx_level = cx_level ?
		max_t(unsigned int, cx_level, RPM_SMD_LEVEL_SVS) : 0;
	ahb_rate = cam_cx_level_to_ahb_rate(cx_level);

	if (cx_level > 0) {
		if (data.ahb_clk && data.ahb_clk_enabled &&
		    ahb_rate < data.cur_ahb_rate) {
			if (clk_set_rate(data.ahb_clk, ahb_rate) == 0)
				data.cur_ahb_rate = ahb_rate;
			else
				pr_err_ratelimited("failed to lower ahb_clk_src to %lu\n",
						   ahb_rate);
		}
		if (!data.pd_active) {
			if (data.mx_dev)
				pm_runtime_resume_and_get(data.mx_dev);
			if (data.cx_dev)
				pm_runtime_resume_and_get(data.cx_dev);
			data.pd_active = true;
		}
		if (data.mx_dev && mx_level > data.cur_mx_level)
			dev_pm_genpd_set_performance_state(data.mx_dev,
							   mx_level);
		if (data.cx_dev && cx_level != data.cur_cx_level)
			dev_pm_genpd_set_performance_state(data.cx_dev,
							   cx_level);
		if (data.mx_dev && mx_level < data.cur_mx_level)
			dev_pm_genpd_set_performance_state(data.mx_dev,
							   mx_level);

		data.cur_cx_level = cx_level;
		data.cur_mx_level = mx_level;

		if (data.ahb_clk) {
			if (!data.ahb_clk_enabled) {
				if (clk_prepare_enable(data.ahb_clk) == 0)
					data.ahb_clk_enabled = true;
				else
					pr_err_ratelimited("failed to enable ahb_clk_src\n");
			}
			if (data.ahb_clk_enabled &&
			    ahb_rate > data.cur_ahb_rate) {
				if (clk_set_rate(data.ahb_clk, ahb_rate) == 0)
					data.cur_ahb_rate = ahb_rate;
				else
					pr_err_ratelimited("failed to raise ahb_clk_src to %lu\n",
							   ahb_rate);
			}
		}

		ahb_bw = (data.votes && ahb_vote < data.cnt) ?
			Bps_to_icc(data.votes[ahb_vote]) :
			Bps_to_icc(320000000);
		if (ahb_bw == 0)
			ahb_bw = Bps_to_icc(150000000);

		icc_set_bw(data.ahb_icc, 0, ahb_bw);

		vfe_on = data.clients[CAM_AHB_CLIENT_VFE0].vote >
			 CAM_AHB_SUSPEND_VOTE ||
			 data.clients[CAM_AHB_CLIENT_VFE1].vote >
			 CAM_AHB_SUSPEND_VOTE ||
			 data.peak_clk_level >= RPM_SMD_LEVEL_SVS_PLUS;
		icc_set_bw(data.vfe_icc, vfe_on ? 600000 : 0,
			   vfe_on ? 1200000 : 0);

		cpp_on = data.clients[CAM_AHB_CLIENT_CPP].vote >
			 CAM_AHB_SUSPEND_VOTE ||
			 data.peak_clk_level >= RPM_SMD_LEVEL_SVS;
		icc_set_bw(data.cpp_icc, cpp_on ? 400000 : 0,
			   cpp_on ? 800000 : 0);
	} else {
		icc_set_bw(data.cpp_icc, 0, 0);
		icc_set_bw(data.vfe_icc, 0, 0);
		icc_set_bw(data.ahb_icc, 0, 0);
		if (data.ahb_clk && data.ahb_clk_enabled) {
			clk_set_rate(data.ahb_clk, 19200000UL);
			clk_disable_unprepare(data.ahb_clk);
			data.ahb_clk_enabled = false;
			data.cur_ahb_rate = 19200000UL;
		}
		if (data.pd_active) {
			if (data.cx_dev) {
				dev_pm_genpd_set_performance_state(data.cx_dev,
								   0);
				pm_runtime_put_sync(data.cx_dev);
			}
			if (data.mx_dev) {
				dev_pm_genpd_set_performance_state(data.mx_dev,
								   0);
				pm_runtime_put_sync(data.mx_dev);
			}
			data.pd_active = false;
		}
		data.cur_cx_level = 0;
		data.cur_mx_level = 0;
	}
}

static int get_vector_index(char *name)
{
	int i = 0, rc = -1;

	for (i = 0; i < data.cnt; i++) {
		if (strcmp(name, data.vectors[i].name) == 0)
			return i;
	}

	return rc;
}

int cam_ahb_clk_init(struct platform_device *pdev)
{
	int i = 0, cnt = 0, rc = 0, index = 0;
	struct device_node *of_node;

	if (!pdev) {
		pr_err("invalid pdev argument\n");
		return -EINVAL;
	}

	of_node = pdev->dev.of_node;
	data.cnt = of_property_count_strings(of_node, "bus-vectors");
	if (data.cnt == 0) {
		pr_err("no vectors strings found in device tree, count=%d\n",
			data.cnt);
		return 0;
	}

	cnt = of_property_count_u32_elems(of_node, "qcom,bus-votes");
	if (cnt == 0) {
		pr_err("no vector values found in device tree, count=%d\n",
			cnt);
		return 0;
	}

	if (data.cnt != cnt) {
		pr_err("vector mismatch num of strings=%u, num of values %d\n",
			data.cnt, cnt);
		return -EINVAL;
	}

	CDBG("number of bus vectors: %d\n", data.cnt);

	data.vectors = devm_kzalloc(&pdev->dev,
		sizeof(struct cam_bus_vector) * cnt,
		GFP_KERNEL);
	if (!data.vectors)
		return -ENOMEM;

	for (i = 0; i < data.cnt; i++) {
		rc = of_property_read_string_index(of_node, "bus-vectors",
				i, &(data.vectors[i].name));
		CDBG("dbg: names[%d] = %s\n", i, data.vectors[i].name);
		if (rc < 0) {
			pr_err("failed\n");
			rc = -EINVAL;
			goto err1;
		}
	}

	data.paths = devm_kzalloc(&pdev->dev,
		sizeof(struct msm_bus_vectors) * cnt,
		GFP_KERNEL);
	if (!data.paths) {
		rc = -ENOMEM;
		goto err1;
	}

	data.usecases = devm_kzalloc(&pdev->dev,
		sizeof(struct msm_bus_paths) * cnt,
		GFP_KERNEL);
	if (!data.usecases) {
		rc = -ENOMEM;
		goto err2;
	}

	data.pbus_data = devm_kzalloc(&pdev->dev,
		sizeof(struct msm_bus_scale_pdata),
		GFP_KERNEL);
	if (!data.pbus_data) {
		rc = -ENOMEM;
		goto err3;
	}

	data.votes = devm_kzalloc(&pdev->dev, sizeof(u32) * cnt,
		GFP_KERNEL);
	if (!data.votes) {
		rc = -ENOMEM;
		goto err4;
	}

	rc = of_property_read_u32_array(of_node, "qcom,bus-votes",
		data.votes, cnt);

	for (i = 0; i < data.cnt; i++) {
		data.paths[i] = (struct msm_bus_vectors) {
			MSM_BUS_MASTER_AMPSS_M0,
			MSM_BUS_SLAVE_CAMERA_CFG,
			0,
			data.votes[i]
		};
		data.usecases[i] = (struct msm_bus_paths) {
			.num_paths = 1,
			.vectors   = &data.paths[i],
		};
		CDBG("dbg: votes[%d] = %u\n", i, data.votes[i]);
	}

	*data.pbus_data = (struct msm_bus_scale_pdata) {
		.name = "msm_camera_ahb",
		.num_usecases = data.cnt,
		.usecase = data.usecases,
	};

	index = get_vector_index("suspend");
	if (index < 0) {
		pr_err("svs vector not supported\n");
		rc = -EINVAL;
		goto err5;
	}

	data.ahb_client =
		msm_bus_scale_register_client(data.pbus_data);
	if (!data.ahb_client) {
		if (!msm_bus_scale_driver_ready()) {
			pr_debug("msm_bus not ready yet, deferring ahb vote registration\n");
		} else {
			pr_err("ahb vote registering failed\n");
			rc = -EINVAL;
			goto err5;
		}
	} else {
		/* request for svs in init */
		msm_bus_scale_client_update_request(data.ahb_client,
			index);
	}
	mutex_lock(&cam_ahb_lock);
	data.ahb_clk_state = CAM_AHB_SUSPEND_VOTE;
	data.probe_done = TRUE;
	mutex_unlock(&cam_ahb_lock);

	CDBG("dbg, done registering ahb votes\n");
	CDBG("dbg, clk state :%u, probe :%d\n",
		data.ahb_clk_state, data.probe_done);
	return rc;

err5:
	data.votes = NULL;
err4:
	data.pbus_data = NULL;
err3:
	data.usecases = NULL;
err2:
	data.paths = NULL;
err1:
	data.vectors = NULL;
	return rc;
}
EXPORT_SYMBOL(cam_ahb_clk_init);

static int cam_consolidate_ahb_vote(enum cam_ahb_clk_client id,
	enum cam_ahb_clk_vote vote)
{
	int i = 0;
	u32 max = 0;

	CDBG("dbg: id :%u, vote : 0x%x\n", id, vote);
	mutex_lock(&cam_ahb_lock);
	if (!data.ahb_client && data.pbus_data) {
		data.ahb_client = msm_bus_scale_register_client(data.pbus_data);
		if (!data.ahb_client) {
			pr_err("ahb vote lazy registering failed\n");
			mutex_unlock(&cam_ahb_lock);
			return -EPROBE_DEFER;
		}
	}
	data.clients[id].vote = vote;

	for (i = 0; i < CAM_AHB_CLIENT_MAX; i++) {
		if (data.clients[i].vote > max)
			max = data.clients[i].vote;
	}

	CDBG("dbg: max vote : %u\n", max);
	if (max != data.ahb_clk_state) {
		msm_bus_scale_client_update_request(data.ahb_client,
			max);
		data.ahb_clk_state = max;
		CDBG("dbg: state : %u, vector : %d\n",
			data.ahb_clk_state, max);
	}
	if (max == CAM_AHB_SUSPEND_VOTE)
		data.peak_clk_level = 0;
	cam_apply_power_icc_votes_locked(max);
	mutex_unlock(&cam_ahb_lock);
	return 0;
}

static int cam_ahb_get_voltage_level(unsigned int corner)
{
	switch (corner) {
	case RPM_REGULATOR_CORNER_NONE:
		return CAM_AHB_SUSPEND_VOTE;

	case RPM_REGULATOR_CORNER_SVS_KRAIT:
	case RPM_REGULATOR_CORNER_SVS_SOC:
		return CAM_AHB_SVS_VOTE;

	case RPM_REGULATOR_CORNER_NORMAL:
		return CAM_AHB_NOMINAL_VOTE;

	case RPM_REGULATOR_CORNER_SUPER_TURBO:
		return CAM_AHB_TURBO_VOTE;

	case RPM_REGULATOR_CORNER_TURBO:
	case RPM_REGULATOR_CORNER_RETENTION:
	default:
		return -EINVAL;
	}
}

int cam_config_ahb_clk(struct device *dev, unsigned long freq,
	enum cam_ahb_clk_client id, enum cam_ahb_clk_vote vote)
{
	struct dev_pm_opp *opp;
	unsigned int corner;
	enum cam_ahb_clk_vote dyn_vote = vote;
	int rc = -EINVAL;

	if (id >= CAM_AHB_CLIENT_MAX) {
		pr_err("err: invalid argument\n");
		return -EINVAL;
	}

	if (data.probe_done != TRUE) {
		pr_err("ahb init is not done yet\n");
		return -EINVAL;
	}

	CDBG("dbg: id :%u, vote : 0x%x\n", id, vote);
	switch (dyn_vote) {
	case CAM_AHB_SUSPEND_VOTE:
	case CAM_AHB_SVS_VOTE:
	case CAM_AHB_NOMINAL_VOTE:
	case CAM_AHB_TURBO_VOTE:
		break;
	case CAM_AHB_DYNAMIC_VOTE:
		if (!dev) {
			pr_err("device is NULL\n");
			return -EINVAL;
		}
		opp = dev_pm_opp_find_freq_exact(dev, freq, true);
		if (IS_ERR(opp)) {
			pr_err("Error on OPP freq :%ld\n", freq);
			return -EINVAL;
		}
		corner = dev_pm_opp_get_voltage(opp);
		if (corner == 0) {
			pr_err("Bad voltage corner for OPP freq :%ld\n", freq);
			return -EINVAL;
		}
		dyn_vote = cam_ahb_get_voltage_level(corner);
		if (dyn_vote < 0) {
			pr_err("Bad vote requested\n");
			return -EINVAL;
		}
		break;
	default:
		pr_err("err: invalid vote argument\n");
		return -EINVAL;
	}

	rc = cam_consolidate_ahb_vote(id, dyn_vote);
	if (rc < 0) {
		pr_err("%s: failed to vote for AHB\n", __func__);
		goto end;
	}

end:
	return rc;
}
EXPORT_SYMBOL(cam_config_ahb_clk);

void cam_ahb_update_clk_vote(unsigned long rate)
{
	unsigned int level;

	if (data.probe_done != TRUE)
		return;

	level = cam_clk_rate_to_level(rate);
	if (!level)
		return;

	mutex_lock(&cam_ahb_lock);
	if (level > data.peak_clk_level) {
		data.peak_clk_level = level;
		cam_apply_power_icc_votes_locked(data.ahb_clk_state);
	}
	mutex_unlock(&cam_ahb_lock);
}
EXPORT_SYMBOL(cam_ahb_update_clk_vote);

void cam_ahb_release_idle_clk_vote(void)
{
	if (data.probe_done != TRUE)
		return;

	mutex_lock(&cam_ahb_lock);
	if (data.ahb_clk_state == CAM_AHB_SUSPEND_VOTE &&
	    data.peak_clk_level > 0) {
		data.peak_clk_level = 0;
		cam_apply_power_icc_votes_locked(CAM_AHB_SUSPEND_VOTE);
	}
	mutex_unlock(&cam_ahb_lock);
}
EXPORT_SYMBOL(cam_ahb_release_idle_clk_vote);

static int cam_power_probe(struct platform_device *pdev)
{
	struct device *cx;
	struct device *mx;
	struct icc_path *ahb;
	struct icc_path *vfe;
	struct icc_path *cpp;
	struct clk *ahb_clk;
	int ret;

	cx = dev_pm_domain_attach_by_name(&pdev->dev, "cx");
	if (IS_ERR(cx))
		return PTR_ERR(cx);

	mx = dev_pm_domain_attach_by_name(&pdev->dev, "mx");
	if (IS_ERR(mx)) {
		ret = PTR_ERR(mx);
		goto err_detach_cx;
	}

	ahb = devm_of_icc_get(&pdev->dev, "cam-ahb");
	if (IS_ERR(ahb)) {
		ret = PTR_ERR(ahb);
		goto err_detach_mx;
	}

	vfe = devm_of_icc_get(&pdev->dev, "vfe-mem");
	if (IS_ERR(vfe)) {
		ret = PTR_ERR(vfe);
		goto err_detach_mx;
	}

	cpp = devm_of_icc_get(&pdev->dev, "cpp-mem");
	if (IS_ERR(cpp)) {
		ret = PTR_ERR(cpp);
		goto err_detach_mx;
	}

	ahb_clk = devm_clk_get(&pdev->dev, "ahb_clk_src");
	if (IS_ERR(ahb_clk)) {
		ret = PTR_ERR(ahb_clk);
		goto err_detach_mx;
	}

	mutex_lock(&cam_ahb_lock);
	data.cx_dev = cx;
	data.mx_dev = mx;
	data.ahb_icc = ahb;
	data.vfe_icc = vfe;
	data.cpp_icc = cpp;
	data.ahb_clk = ahb_clk;
	data.cur_ahb_rate = clk_get_rate(ahb_clk);
	if (data.ahb_clk_state > CAM_AHB_SUSPEND_VOTE ||
	    data.peak_clk_level > 0)
		cam_apply_power_icc_votes_locked(data.ahb_clk_state);
	mutex_unlock(&cam_ahb_lock);

	return 0;

err_detach_mx:
	if (mx)
		dev_pm_domain_detach(mx, true);
err_detach_cx:
	if (cx)
		dev_pm_domain_detach(cx, true);
	return ret;
}

static const struct of_device_id cam_power_dt_match[] = {
	{ .compatible = "qcom,msm-cam-power" },
	{ }
};

static struct platform_driver cam_power_driver = {
	.probe = cam_power_probe,
	.driver = {
		.name = "msm-cam-power",
		.of_match_table = cam_power_dt_match,
	},
};
module_platform_driver(cam_power_driver);
