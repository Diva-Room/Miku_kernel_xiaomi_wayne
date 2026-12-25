// SPDX-License-Identifier: GPL-2.0-only
/* Copyright (c) 2020, The Linux Foundation. All rights reserved. */

#include <linux/delay.h>
#include <linux/device.h>
#include <linux/interrupt.h>
#include <linux/kernel.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of_address.h>
#include <linux/of_device.h>
#include <linux/of_irq.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/regmap.h>
#include <linux/types.h>
#include <linux/workqueue.h>

/* SOC */
#define BATT_MONOTONIC_SOC		0x009

/* BATT */
#define PARAM_ADDR_BATT_TEMP		0x150
#define BATT_INFO_JEITA_COLD		0x162
#define BATT_INFO_JEITA_COOL		0x163
#define BATT_INFO_JEITA_WARM		0x164
#define BATT_INFO_JEITA_HOT		0x165
#define PARAM_ADDR_BATT_VOLTAGE		0x1a0
#define PARAM_ADDR_BATT_CURRENT		0x1a2

/* MEMIF */
#define MEM_INTF_CFG			0x450
#define MEM_ACCESS_REQ_BIT		BIT(7)
#define IACS_SLCT_BIT			BIT(5)
#define MEM_INTF_IMA_CTL		0x451
#define IMA_WR_EN_BIT			BIT(6)
#define IMA_CTL_MASK			GENMASK(7, 6)
#define MEM_INTF_IMA_CFG		0x452
#define STATIC_CLK_EN_BIT		BIT(4)
#define IACS_INTR_SRC_SLCT_BIT		BIT(3)
#define IACS_CLR_BIT			BIT(2)
#define MEM_INTF_IMA_OPR_STS		0x454
#define IACS_RDY_BIT			BIT(1)
#define MEM_INTF_IMA_EXP_STS		0x455
#define MEM_INTF_IMA_HW_STS		0x456
#define MEM_INTF_FG_BEAT_COUNT		0x457
#define BEAT_COUNT_MASK			GENMASK(3, 0)
#define MEM_INTF_IMA_ERR_STS		0x45f
#define MEM_INTF_IMA_BYTE_EN		0x460
#define MEM_INTF_ADDR_LSB		0x461
#define MEM_INTF_ADDR_MSB		0x462
#define MEM_INTF_WR_DATA0		0x463
#define MEM_INTF_WR_DATA3		0x466
#define MEM_INTF_RD_DATA0		0x467
#define MEM_INTF_RD_DATA3		0x46a
#define MEM_IF_DMA_STS			0x470
#define MEM_IF_DMA_CTL			0x471

/* Gen3 FG SRAM words (common to PMI8998 v1/v2 and PM660) */
#define FG_SRAM_KI_COEFF_FULL_SOC_WORD		12
#define FG_SRAM_KI_COEFF_FULL_SOC_OFFSET	2
#define FG_SRAM_BATT_SOC_WORD			91
#define FG_SRAM_FULL_SOC_WORD			93
#define FG_SRAM_FULL_SOC_OFFSET			2
#define FG_SRAM_MONOTONIC_SOC_WORD		94
#define FG_SRAM_MONOTONIC_SOC_OFFSET		2

/* KI_COEFF_FULL_SOC raw encoding (244.141 / 1000 per LSB): 733 -> 0x03 */
#define FG_KI_COEFF_FULL_SOC_CHG		3
#define FG_KI_COEFF_FULL_SOC_DISCHG		0
#define FG_FULL_SOC_DRIFT_TOLERANCE		0x0100

/* Sanity bounds for syncing FULL_SOC on genuine charge completion */
#define FG_FULL_SYNC_MIN_CAP		90
#define FG_FULL_SYNC_MIN_BSOC		0xe600 /* ~90% of 0xffff */
#define FG_FULL_SYNC_VOLT_MARGIN_UV	150000

#define BATT_TEMP_LSB_MASK		GENMASK(7, 0)
#define BATT_TEMP_MSB_MASK		GENMASK(2, 0)

struct pmi8998_fg_chip {
	struct device *dev;
	unsigned int base;
	struct regmap *regmap;
	struct notifier_block nb;
	struct mutex sram_lock;

	struct power_supply *batt_psy;
	struct power_supply *chg_psy;
	int status;
	int voltage_max_uv;
	int ki_coeff_full_soc;
	bool full_synced;
	bool was_full;
	struct delayed_work status_changed_work;
	struct work_struct full_soc_work;
};

/************************
 * IO FUNCTIONS
 * **********************/

/**
 * @brief pmi8998_fg_read() - Read multiple registers with regmap_bulk_read
 *
 * @param chip Pointer to chip
 * @param val Pointer to read values into
 * @param addr Address to read from
 * @param len Number of registers (bytes) to read
 * @return int 0 on success, negative errno on error
 */
static int pmi8998_fg_read(struct pmi8998_fg_chip *chip, u8 *val, u16 addr, int len)
{
	if (((chip->base + addr) & 0xff00) == 0)
		return -EINVAL;

	dev_vdbg(chip->dev, "%s: Reading 0x%x bytes from 0x%x", __func__, len, addr);

	return regmap_bulk_read(chip->regmap, chip->base + addr, val, len);
}

/**
 * @brief pmi8998_fg_write() - Write multiple registers with regmap_bulk_write
 *
 * @param chip Pointer to chip
 * @param val Pointer to write values from
 * @param addr Address to write to
 * @param len Number of registers (bytes) to write
 * @return int 0 on success, negative errno on error
 */
static int pmi8998_fg_write(struct pmi8998_fg_chip *chip, u8 *val, u16 addr, int len)
{
	bool sec_access = (addr & 0xff) > 0xd0;
	u8 sec_addr_val = 0xa5;
	int ret;

	if (((chip->base + addr) & 0xff00) == 0)
		return -EINVAL;

	dev_vdbg(chip->dev, "%s: Writing 0x%x to 0x%x", __func__, *val, addr);

	if (sec_access) {
		ret = regmap_bulk_write(chip->regmap,
					((chip->base + addr) & 0xff00) | 0xd0,
				&sec_addr_val, 1);
		if (ret)
			return ret;
	}

	return regmap_bulk_write(chip->regmap, chip->base + addr, val, len);
}

/**
 * @brief pmi8998_fg_masked_write() - like pmi8998_fg_write but applies
 * a mask first.
 *
 * @param chip Pointer to chip
 * @param val Pointer to write values from
 * @param addr Address to write to
 * @param len Number of registers (bytes) to write
 * @return int 0 on success, negative errno on error
 */
static int pmi8998_fg_masked_write(struct pmi8998_fg_chip *chip, u16 addr, u8 mask, u8 val)
{
	u8 reg;
	int ret;

	ret = pmi8998_fg_read(chip, &reg, addr, 1);
	if (ret)
		return ret;

	reg &= ~mask;
	reg |= val & mask;

	return pmi8998_fg_write(chip, &reg, addr, 1);
}

/*************************
 * BATTERY STATUS
 * ***********************/

/**
 * @brief pmi8998_fg_get_capacity() - Get remaining capacity of battery
 *
 * @param chip Pointer to chip
 * @param val Pointer to store value at
 * @return int 0 on success, negative errno on error
 */
static int pmi8998_fg_get_capacity(struct pmi8998_fg_chip *chip, int *val)
{
	u8 cap[2];
	int ret;

	ret = pmi8998_fg_read(chip, cap, BATT_MONOTONIC_SOC, 2);
	if (ret) {
		dev_err(chip->dev, "Failed to read capacity: %d", ret);
		return ret;
	}

	if (cap[0] != cap[1])
		cap[0] = cap[0] < cap[1] ? cap[0] : cap[1];

	if (cap[0] == 0xff)
		*val = 100;
	else if (cap[0] == 0)
		*val = 0;
	else
		*val = DIV_ROUND_CLOSEST((cap[0] - 1) * 98, 0xff - 2) + 1;

	return 0;
}

/*************************
 * BATTERY STATUS, GEN3
 * ***********************/

/**
 * @brief pmi8998_fg_get_temperature() - Get temperature of battery
 *
 * @param chip Pointer to chip
 * @param val Pointer to store value at
 * @return int 0 on success, negative errno on error
 */
static int pmi8998_fg_get_temperature(struct pmi8998_fg_chip *chip, int *val)
{
	int temp;
	u8 readval[2];
	int ret;

	ret = pmi8998_fg_read(chip, readval, PARAM_ADDR_BATT_TEMP, 2);
	if (ret) {
		dev_err(chip->dev, "Failed to read temperature: %d\n", ret);
		return ret;
	}

	temp = ((readval[1] & BATT_TEMP_MSB_MASK) << 8) |
		(readval[0] & BATT_TEMP_LSB_MASK);
	temp = DIV_ROUND_CLOSEST(temp * 10, 4);

	*val = temp - 2730;
	return 0;
}

/**
 * @brief pmi8998_fg_get_current() - Get current being drawn from battery
 *
 * @param chip Pointer to chip
 * @param val Pointer to store value at
 * @return int 0 on success, negative errno on error
 */
static int pmi8998_fg_get_current(struct pmi8998_fg_chip *chip, int *val)
{
	s16 temp;
	u8 readval[2];
	int ret;

	ret = pmi8998_fg_read(chip, readval, PARAM_ADDR_BATT_CURRENT, 2);
	if (ret) {
		dev_err(chip->dev, "Failed to read current: %d\n", ret);
		return ret;
	}

	//handle rev 1 too
	temp = (s16)(readval[1] << 8 | readval[0]);
	*val = div_s64((s64)temp * 488281, 1000);

	/*
	 * PSY API expects charging batteries to report a positive current, which is inverted
	 * to what the PMIC reports.
	 */
	*val = -*val;

	return 0;
}

/**
 * @brief pmi8998_fg_get_voltage() - Get voltage of battery
 *
 * @param chip Pointer to chip
 * @param val Pointer to store value at
 * @return int 0 on success, negative errno on error
 */
static int pmi8998_fg_get_voltage(struct pmi8998_fg_chip *chip, int *val)
{
	int temp;
	u8 readval[2];
	int ret;

	ret = pmi8998_fg_read(chip, readval, PARAM_ADDR_BATT_VOLTAGE, 2);
	if (ret) {
		dev_err(chip->dev, "Failed to read voltage: %d\n", ret);
		return ret;
	}

	//handle rev 1 too
	temp = readval[1] << 8 | readval[0];
	*val = div_u64((u64)temp * 122070, 1000);
	return 0;
}

/**
 * @brief pmi8998_fg_get_temp_threshold() - Get configured temperature thresholds
 *
 * @param chip Pointer to chip
 * @param psp Power supply property of temperature limit
 * @param val Pointer to store value at
 * @return int 0 on success, negative errno on error
 */
static int pmi8998_fg_get_temp_threshold(struct pmi8998_fg_chip *chip,
					 enum power_supply_property psp, int *val)
{
	u8 temp;
	u16 reg;
	int ret;

	switch (psp) {
	case POWER_SUPPLY_PROP_TEMP_MIN:
		reg = BATT_INFO_JEITA_COLD;
		break;
	case POWER_SUPPLY_PROP_TEMP_MAX:
		reg = BATT_INFO_JEITA_HOT;
		break;
	case POWER_SUPPLY_PROP_TEMP_ALERT_MIN:
		reg = BATT_INFO_JEITA_COOL;
		break;
	case POWER_SUPPLY_PROP_TEMP_ALERT_MAX:
		reg = BATT_INFO_JEITA_WARM;
		break;
	default:
		return -EINVAL;
	}

	ret = pmi8998_fg_read(chip, &temp, reg, 1);
	if (ret < 0) {
		dev_err(chip->dev, "Failed to read JEITA property %d level: %d\n", psp, ret);
		return ret;
	}

	/* Resolution is 0.5C. Base is -30C. */
	*val = (((5 * temp) / 10) - 30) * 10;
	return 0;
}

/************************
 * BATTERY POWER SUPPLY
 * **********************/

static enum power_supply_property pmi8998_fg_props[] = {
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_TECHNOLOGY,
	POWER_SUPPLY_PROP_CAPACITY,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_TEMP,
	POWER_SUPPLY_PROP_TEMP_MIN,
	POWER_SUPPLY_PROP_TEMP_MAX,
	POWER_SUPPLY_PROP_TEMP_ALERT_MIN,
	POWER_SUPPLY_PROP_TEMP_ALERT_MAX,
};

static int pmi8998_fg_get_property(struct power_supply *psy,
				   enum power_supply_property psp,
				   union power_supply_propval *val)
{
	struct pmi8998_fg_chip *chip = power_supply_get_drvdata(psy);
	int temp, ret = 0;

	dev_dbg(chip->dev, "Getting property: %d", psp);

	switch (psp) {
	case POWER_SUPPLY_PROP_STATUS:
		/* Get status from charger if available */
		if (chip->chg_psy &&
		    chip->status != POWER_SUPPLY_STATUS_UNKNOWN) {
			val->intval = chip->status;
		} else {
			/*
			 * Fall back to capacity and current-based
			 * status checking
			 */
			ret = pmi8998_fg_get_capacity(chip, &temp);
			if (ret) {
				val->intval = POWER_SUPPLY_STATUS_UNKNOWN;
				break;
			}
			if (temp == 100) {
				val->intval = POWER_SUPPLY_STATUS_FULL;
				break;
			}

			ret = pmi8998_fg_get_current(chip, &temp);
			if (ret) {
				val->intval = POWER_SUPPLY_STATUS_UNKNOWN;
				break;
			}
			if (temp > 0)
				val->intval = POWER_SUPPLY_STATUS_CHARGING;
			else if (temp < 0)
				val->intval = POWER_SUPPLY_STATUS_DISCHARGING;
			else
				val->intval = POWER_SUPPLY_STATUS_NOT_CHARGING;
		}

		break;
	case POWER_SUPPLY_PROP_TECHNOLOGY:
		val->intval = POWER_SUPPLY_TECHNOLOGY_LION;
		break;
	case POWER_SUPPLY_PROP_CAPACITY:
		ret = pmi8998_fg_get_capacity(chip, &val->intval);
		break;
	case POWER_SUPPLY_PROP_CURRENT_NOW:
		ret = pmi8998_fg_get_current(chip, &val->intval);
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		ret = pmi8998_fg_get_voltage(chip, &val->intval);
		break;
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = 1;
		break;
	case POWER_SUPPLY_PROP_TEMP:
		ret = pmi8998_fg_get_temperature(chip, &val->intval);
		break;
	case POWER_SUPPLY_PROP_TEMP_MIN:
	case POWER_SUPPLY_PROP_TEMP_MAX:
	case POWER_SUPPLY_PROP_TEMP_ALERT_MIN:
	case POWER_SUPPLY_PROP_TEMP_ALERT_MAX:
		ret = pmi8998_fg_get_temp_threshold(chip, psp, &val->intval);
		break;
	default:
		dev_err(chip->dev, "invalid property: %d\n", psp);
		return -EINVAL;
	}

	return ret;
}

static const struct power_supply_desc batt_psy_desc = {
	.name = IS_ENABLED(CONFIG_MACH_XIAOMI) ? "battery" : "qcom-battery",
	.type = POWER_SUPPLY_TYPE_BATTERY,
	.properties = pmi8998_fg_props,
	.num_properties = ARRAY_SIZE(pmi8998_fg_props),
	.get_property = pmi8998_fg_get_property,
};

/********************
 * INIT FUNCTIONS
 * ******************/

static int pmi8998_fg_iacs_clear_sequence(struct pmi8998_fg_chip *chip)
{
	u8 temp, hw_sts = 0, exp_sts = 0;
	int ret, tries = 250;

	/* Follow the Gen3 FG IMA clear sequence */
	ret = pmi8998_fg_masked_write(chip, MEM_INTF_IMA_CFG,
				      IACS_CLR_BIT | STATIC_CLK_EN_BIT,
				      IACS_CLR_BIT | STATIC_CLK_EN_BIT);
	if (ret) {
		dev_err(chip->dev, "Failed to write IMA_CFG: %d\n", ret);
		return ret;
	}

	ret = pmi8998_fg_masked_write(chip, MEM_INTF_IMA_CTL, IMA_CTL_MASK, 0);
	if (ret) {
		dev_err(chip->dev, "Failed to write IMA_CTL: %d\n", ret);
		goto release_clr;
	}

	ret = pmi8998_fg_masked_write(chip, MEM_INTF_CFG,
				      MEM_ACCESS_REQ_BIT | IACS_SLCT_BIT,
				      MEM_ACCESS_REQ_BIT | IACS_SLCT_BIT);
	if (ret) {
		dev_err(chip->dev, "Failed to set MEM_INTF_CFG: %d\n", ret);
		goto release_clr;
	}

	usleep_range(35, 40);

	while (tries--) {
		temp = 0x0;
		ret = pmi8998_fg_write(chip, &temp, MEM_INTF_ADDR_MSB, 1);
		if (ret) {
			dev_err(chip->dev, "Failed to write MEM_INTF_ADDR_MSB: %d\n", ret);
			goto release_req;
		}

		temp = 0x0;
		ret = pmi8998_fg_write(chip, &temp, MEM_INTF_WR_DATA3, 1);
		if (ret) {
			dev_err(chip->dev, "Failed to write WR_DATA3: %d\n", ret);
			goto release_req;
		}

		ret = pmi8998_fg_read(chip, &temp, MEM_INTF_RD_DATA3, 1);
		if (ret) {
			dev_err(chip->dev, "Failed to read RD_DATA3: %d\n", ret);
			goto release_req;
		}

		usleep_range(35, 40);

		ret = pmi8998_fg_read(chip, &hw_sts, MEM_INTF_IMA_HW_STS, 1);
		if (ret) {
			dev_err(chip->dev, "Failed to read IMA_HW_STS: %d\n", ret);
			goto release_req;
		}
		if (hw_sts != 0)
			continue;

		ret = pmi8998_fg_read(chip, &exp_sts, MEM_INTF_IMA_EXP_STS, 1);
		if (ret) {
			dev_err(chip->dev, "Failed to read IMA_EXP_STS: %d\n", ret);
			goto release_req;
		}
		if (exp_sts == 0)
			break;
	}

	if (hw_sts || exp_sts)
		dev_warn(chip->dev, "Failed to clear IMA error: hw_sts=%#x exp_sts=%#x\n",
			 hw_sts, exp_sts);

release_req:
	pmi8998_fg_masked_write(chip, MEM_INTF_IMA_CFG, IACS_CLR_BIT, 0);
	udelay(5);
	pmi8998_fg_masked_write(chip, MEM_INTF_CFG,
				MEM_ACCESS_REQ_BIT | IACS_SLCT_BIT, 0);
	usleep_range(35, 40);
	return ret;

release_clr:
	pmi8998_fg_masked_write(chip, MEM_INTF_IMA_CFG, IACS_CLR_BIT, 0);
	return ret;
}

static int pmi8998_fg_clear_ima(struct pmi8998_fg_chip *chip, bool check_hw_sts)
{
	u8 err_sts, exp_sts, hw_sts;
	bool run_err_clr_seq = false;
	int ret;

	ret = pmi8998_fg_read(chip, &err_sts, MEM_INTF_IMA_ERR_STS, 1);
	if (ret) {
		dev_err(chip->dev, "Failed to read IMA_ERR_STS: %d\n", ret);
		return ret;
	}

	ret = pmi8998_fg_read(chip, &exp_sts,
			      MEM_INTF_IMA_EXP_STS, 1);
	if (ret) {
		dev_err(chip->dev, "Failed to read IMA_EXP_STS: %d\n", ret);
		return ret;
	}

	if (check_hw_sts) {
		ret = pmi8998_fg_read(chip, &hw_sts,
				      MEM_INTF_IMA_HW_STS, 1);
		if (ret) {
			dev_err(chip->dev, "Failed to read IMA_HW_STS: %d\n", ret);
			return ret;
		}
		/*
		 * Lower nibble should be equal to upper nibble before SRAM
		 * transactions begins from SW side.
		 */
		if ((hw_sts & 0x0f) != hw_sts >> 4) {
			dev_dbg(chip->dev, "IMA HW not in correct state, hw_sts=%x\n",
				hw_sts);
			run_err_clr_seq = true;
		}
	}

	if (exp_sts & (BIT(0) | BIT(1) | BIT(3) |
		BIT(4) | BIT(5) | BIT(6) |
		BIT(7))) {
		dev_dbg(chip->dev, "IMA exception bit set, exp_sts=%x\n", exp_sts);
		run_err_clr_seq = true;
	}

	if (run_err_clr_seq) {
		ret = pmi8998_fg_iacs_clear_sequence(chip);
		if (!ret)
			return -EAGAIN;
	}

	return 0;
}

static int pmi8998_fg_check_iacs_ready(struct pmi8998_fg_chip *chip)
{
	u8 opr_sts = 0;
	int ret, tries = 250;

	usleep_range(30, 35);
	while (tries--) {
		ret = pmi8998_fg_read(chip, &opr_sts, MEM_INTF_IMA_OPR_STS, 1);
		if (ret)
			return ret;

		if (opr_sts & IACS_RDY_BIT)
			return 0;

		usleep_range(5000, 7000);
	}

	dev_warn(chip->dev, "IACS_RDY timeout, opr_sts=%#x\n", opr_sts);
	ret = pmi8998_fg_clear_ima(chip, false);
	if (ret)
		return ret;

	return -EBUSY;
}

static int pmi8998_fg_ima_wait_available(struct pmi8998_fg_chip *chip)
{
	u8 cfg = 0;
	int ret, tries;

	for (tries = 0; tries < 5; tries++) {
		ret = pmi8998_fg_read(chip, &cfg, MEM_INTF_CFG, 1);
		if (ret)
			return ret;

		if (!(cfg & MEM_ACCESS_REQ_BIT))
			return 0;

		usleep_range(4000, 4100);
	}

	return -EBUSY;
}

static int pmi8998_fg_sram_read_word(struct pmi8998_fg_chip *chip,
				     u16 word, u8 offset, u8 *val, u8 len)
{
	u8 addr[2], start_beat, end_beat;
	int ret, tries;

	if (!len || offset + len > 4)
		return -EINVAL;

	mutex_lock(&chip->sram_lock);
	for (tries = 0; tries < 3; tries++) {
		bool acquired = false;

		ret = pmi8998_fg_ima_wait_available(chip);
		if (ret)
			goto release;

		ret = pmi8998_fg_masked_write(chip, MEM_INTF_CFG,
					      MEM_ACCESS_REQ_BIT | IACS_SLCT_BIT,
					      MEM_ACCESS_REQ_BIT | IACS_SLCT_BIT);
		if (ret)
			goto release;
		acquired = true;

		ret = pmi8998_fg_masked_write(chip, MEM_INTF_IMA_CTL,
					      IMA_CTL_MASK, 0);
		if (ret)
			goto release;

		ret = pmi8998_fg_check_iacs_ready(chip);
		if (ret)
			goto release;

		addr[0] = word & 0xff;
		addr[1] = 0;
		ret = pmi8998_fg_write(chip, addr, MEM_INTF_ADDR_LSB, 2);
		if (ret)
			goto release;

		ret = pmi8998_fg_check_iacs_ready(chip);
		if (ret)
			goto release;

		ret = pmi8998_fg_read(chip, &start_beat, MEM_INTF_FG_BEAT_COUNT, 1);
		if (ret)
			goto release;
		start_beat &= BEAT_COUNT_MASK;

		ret = pmi8998_fg_read(chip, val, MEM_INTF_RD_DATA0 + offset, len);
		if (ret)
			goto release;

		ret = pmi8998_fg_clear_ima(chip, false);
		if (ret)
			goto release;

		ret = pmi8998_fg_check_iacs_ready(chip);
		if (ret)
			goto release;

		ret = pmi8998_fg_read(chip, &end_beat, MEM_INTF_FG_BEAT_COUNT, 1);
		if (ret)
			goto release;
		end_beat &= BEAT_COUNT_MASK;

		if (start_beat != end_beat)
			ret = -EAGAIN;

release:
		if (acquired)
			pmi8998_fg_masked_write(chip, MEM_INTF_CFG,
						MEM_ACCESS_REQ_BIT | IACS_SLCT_BIT, 0);
		if (ret != -EAGAIN)
			break;
	}
	mutex_unlock(&chip->sram_lock);

	return ret;
}

static int pmi8998_fg_sram_write_word(struct pmi8998_fg_chip *chip,
				      u16 word, u8 offset, const u8 *val, u8 len)
{
	u8 addr[2], buf[4], byte_enable, dummy = 0;
	int ret, tries;

	if (!len || offset + len > 4)
		return -EINVAL;

	byte_enable = GENMASK(offset + len - 1, offset);
	memcpy(buf, val, len);

	mutex_lock(&chip->sram_lock);
	for (tries = 0; tries < 3; tries++) {
		bool acquired = false;

		ret = pmi8998_fg_ima_wait_available(chip);
		if (ret)
			goto release;

		ret = pmi8998_fg_masked_write(chip, MEM_INTF_CFG,
					      MEM_ACCESS_REQ_BIT | IACS_SLCT_BIT,
					      MEM_ACCESS_REQ_BIT | IACS_SLCT_BIT);
		if (ret)
			goto release;
		acquired = true;

		ret = pmi8998_fg_masked_write(chip, MEM_INTF_IMA_CTL,
					      IMA_CTL_MASK, IMA_WR_EN_BIT);
		if (ret)
			goto release;

		ret = pmi8998_fg_check_iacs_ready(chip);
		if (ret)
			goto release;

		addr[0] = word & 0xff;
		addr[1] = 0;
		ret = pmi8998_fg_write(chip, addr, MEM_INTF_ADDR_LSB, 2);
		if (ret)
			goto release;

		ret = pmi8998_fg_write(chip, &byte_enable, MEM_INTF_IMA_BYTE_EN, 1);
		if (ret)
			goto release;

		ret = pmi8998_fg_write(chip, buf, MEM_INTF_WR_DATA0 + offset, len);
		if (ret)
			goto release;

		if (!(byte_enable & BIT(3))) {
			ret = pmi8998_fg_write(chip, &dummy, MEM_INTF_WR_DATA3, 1);
			if (ret)
				goto release;
		}

		ret = pmi8998_fg_clear_ima(chip, false);
		if (ret)
			goto release;

		ret = pmi8998_fg_check_iacs_ready(chip);

release:
		if (acquired)
			pmi8998_fg_masked_write(chip, MEM_INTF_CFG,
						MEM_ACCESS_REQ_BIT | IACS_SLCT_BIT, 0);
		if (ret != -EAGAIN)
			break;
	}
	mutex_unlock(&chip->sram_lock);

	return ret;
}

static int pmi8998_fg_set_ki_coeff_full_soc(struct pmi8998_fg_chip *chip, u8 val)
{
	int ret;

	if (chip->ki_coeff_full_soc == val)
		return 0;

	ret = pmi8998_fg_sram_write_word(chip, FG_SRAM_KI_COEFF_FULL_SOC_WORD,
					 FG_SRAM_KI_COEFF_FULL_SOC_OFFSET,
					 &val, 1);
	if (ret) {
		dev_warn(chip->dev,
			 "Failed to write KI_COEFF_FULL_SOC=%u: %d\n",
			 val, ret);
		return ret;
	}

	chip->ki_coeff_full_soc = val;
	return 0;
}

static int pmi8998_fg_anchor_full_soc(struct pmi8998_fg_chip *chip,
				      int expected_status, bool force,
				      u16 *out_bsoc, u16 *out_prev_full,
				      u16 *out_rb_full, u8 *out_rb_ki)
{
	u8 bsoc[2], cur_full[2], rb_full[2], full[2] = { 0xff, 0xff };
	u8 beat0, beat, start_beat, end_beat, rb_ki = 0;
	u16 bsoc_val, cur_full_val;
	int ret = 0, attempt, i;

	for (attempt = 0; attempt < 3; attempt++) {
		ret = pmi8998_fg_read(chip, &beat0, MEM_INTF_FG_BEAT_COUNT, 1);
		if (ret)
			return ret;
		beat0 &= BEAT_COUNT_MASK;
		beat = beat0;

		for (i = 0; i < 40; i++) {
			msleep(50);
			ret = pmi8998_fg_read(chip, &beat, MEM_INTF_FG_BEAT_COUNT, 1);
			if (ret)
				return ret;
			beat &= BEAT_COUNT_MASK;
			if (beat != beat0)
				break;
		}
		if (beat == beat0)
			return -ETIMEDOUT;

		if (READ_ONCE(chip->status) != expected_status)
			return -ECANCELED;

		start_beat = beat;

		ret = pmi8998_fg_sram_read_word(chip, FG_SRAM_BATT_SOC_WORD, 2,
						bsoc, 2);
		if (ret)
			continue;

		ret = pmi8998_fg_sram_read_word(chip, FG_SRAM_FULL_SOC_WORD,
						FG_SRAM_FULL_SOC_OFFSET,
						cur_full, 2);
		if (ret)
			continue;

		bsoc_val = bsoc[0] | (bsoc[1] << 8);
		cur_full_val = cur_full[0] | (cur_full[1] << 8);
		if (bsoc_val < FG_FULL_SYNC_MIN_BSOC) {
			dev_dbg(chip->dev, "Skipping FULL_SOC sync: bsoc=0x%04x too low\n",
				bsoc_val);
			return -ERANGE;
		}

		if (!force && cur_full_val <= bsoc_val + FG_FULL_SOC_DRIFT_TOLERANCE) {
			*out_bsoc = bsoc_val;
			*out_prev_full = cur_full_val;
			return 1;
		}

		ret = pmi8998_fg_sram_write_word(chip, FG_SRAM_FULL_SOC_WORD,
						 FG_SRAM_FULL_SOC_OFFSET, bsoc, 2);
		if (ret)
			continue;

		ret = pmi8998_fg_sram_write_word(chip, FG_SRAM_MONOTONIC_SOC_WORD,
						 FG_SRAM_MONOTONIC_SOC_OFFSET, full, 2);
		if (ret)
			continue;

		ret = pmi8998_fg_read(chip, &end_beat, MEM_INTF_FG_BEAT_COUNT, 1);
		if (ret)
			continue;
		end_beat &= BEAT_COUNT_MASK;

		if (end_beat == start_beat) {
			if (pmi8998_fg_sram_read_word(chip, FG_SRAM_FULL_SOC_WORD,
						      FG_SRAM_FULL_SOC_OFFSET,
						      rb_full, 2))
				memcpy(rb_full, bsoc, sizeof(rb_full));
			pmi8998_fg_sram_read_word(chip, FG_SRAM_KI_COEFF_FULL_SOC_WORD,
						  FG_SRAM_KI_COEFF_FULL_SOC_OFFSET,
						  &rb_ki, 1);
			*out_bsoc = bsoc_val;
			*out_prev_full = cur_full_val;
			*out_rb_full = rb_full[0] | (rb_full[1] << 8);
			*out_rb_ki = rb_ki;
			return 0;
		}
		ret = -EAGAIN;
	}

	return ret;
}

static void pmi8998_fg_sync_full_soc_work(struct work_struct *work)
{
	struct pmi8998_fg_chip *chip = container_of(work, struct pmi8998_fg_chip,
						    full_soc_work);
	union power_supply_propval propval;
	int status, cap, vbatt_uv, ret;
	u16 bsoc_val = 0, prev_full = 0, rb_full = 0;
	u8 ki_target, rb_ki = 0;

	if (!chip->chg_psy)
		return;

	status = READ_ONCE(chip->status);
	ret = pmi8998_fg_get_capacity(chip, &cap);
	if (ret)
		return;

	ki_target = (status == POWER_SUPPLY_STATUS_CHARGING && cap < 98) ?
		    FG_KI_COEFF_FULL_SOC_CHG : FG_KI_COEFF_FULL_SOC_DISCHG;
	pmi8998_fg_set_ki_coeff_full_soc(chip, ki_target);

	if (status == POWER_SUPPLY_STATUS_FULL) {
		if (chip->full_synced)
			return;

		ret = power_supply_get_property(chip->chg_psy, POWER_SUPPLY_PROP_HEALTH,
						&propval);
		if (ret || propval.intval != POWER_SUPPLY_HEALTH_GOOD)
			return;

		if (cap < FG_FULL_SYNC_MIN_CAP)
			return;

		if (chip->voltage_max_uv > FG_FULL_SYNC_VOLT_MARGIN_UV) {
			ret = pmi8998_fg_get_voltage(chip, &vbatt_uv);
			if (ret ||
			    vbatt_uv < chip->voltage_max_uv - FG_FULL_SYNC_VOLT_MARGIN_UV)
				return;
		}

		ret = pmi8998_fg_anchor_full_soc(chip, POWER_SUPPLY_STATUS_FULL,
						 cap < 100, &bsoc_val,
						 &prev_full, &rb_full, &rb_ki);
		if (ret >= 0) {
			chip->full_synced = true;
			chip->was_full = true;
			if (ret == 0) {
				dev_dbg(chip->dev,
					"Synced FULL_SOC: 0x%04x -> 0x%04x (bsoc=0x%04x, ki=%u, capacity %d%% -> 100%%)\n",
					 prev_full, rb_full, bsoc_val, rb_ki, cap);
				power_supply_changed(chip->batt_psy);
			}
		} else if (ret != -ECANCELED && ret != -ERANGE) {
			dev_warn(chip->dev, "Failed to sync FULL_SOC on full charge: %d\n", ret);
		}
	} else if (status == POWER_SUPPLY_STATUS_DISCHARGING && chip->was_full) {
		chip->was_full = false;
		chip->full_synced = false;
		if (cap < FG_FULL_SYNC_MIN_CAP)
			return;

		ret = pmi8998_fg_anchor_full_soc(chip, POWER_SUPPLY_STATUS_DISCHARGING,
						 false, &bsoc_val,
						 &prev_full, &rb_full, &rb_ki);
		if (ret == 0) {
			dev_dbg(chip->dev,
				"Anchored FULL_SOC on unplug: 0x%04x -> 0x%04x (bsoc=0x%04x, ki=%u, capacity=%d%%)\n",
				 prev_full, rb_full, bsoc_val, rb_ki, cap);
			power_supply_changed(chip->batt_psy);
		} else if (ret < 0 && ret != -ECANCELED && ret != -ERANGE) {
			dev_warn(chip->dev, "Failed to anchor FULL_SOC on unplug: %d\n", ret);
		}
	} else {
		chip->full_synced = false;
		if (status == POWER_SUPPLY_STATUS_CHARGING && cap < 98)
			chip->was_full = false;
	}
}

static irqreturn_t pmi8998_fg_handle_soc_delta(int irq, void *data)
{
	struct pmi8998_fg_chip *chip = data;

	/* Signal change in state of charge */
	power_supply_changed(chip->batt_psy);
	dev_dbg(chip->dev, "SOC changed");

	return IRQ_HANDLED;
}

static void pmi8998_fg_status_changed_worker(struct work_struct *work)
{
	struct pmi8998_fg_chip *chip = container_of(work, struct pmi8998_fg_chip,
						    status_changed_work.work);

	power_supply_changed(chip->batt_psy);
}

static int pmi8998_fg_notifier_call(struct notifier_block *nb, unsigned long val, void *v)
{
	struct pmi8998_fg_chip *chip = container_of(nb, struct pmi8998_fg_chip, nb);
	struct power_supply *psy = v;
	union power_supply_propval propval;
	int ret;

	if (psy == chip->chg_psy) {
		ret = power_supply_get_property(psy,
						POWER_SUPPLY_PROP_STATUS, &propval);
		if (ret)
			WRITE_ONCE(chip->status, POWER_SUPPLY_STATUS_UNKNOWN);
		else
			WRITE_ONCE(chip->status, propval.intval);

		schedule_work(&chip->full_soc_work);

		power_supply_changed(chip->batt_psy);

		if (READ_ONCE(chip->status) == POWER_SUPPLY_STATUS_UNKNOWN) {
			/*
			 * REVISIT: Find better solution or remove current-based
			 * status checking once checking is properly implemented
			 * in charger drivers

			 * Sometimes it take a while for current to stabilize,
			 * so signal property change again later to make sure
			 * current-based status is properly detected.
			 */
			cancel_delayed_work_sync(&chip->status_changed_work);
			schedule_delayed_work(&chip->status_changed_work,
					      msecs_to_jiffies(1000));
		}
	}

	return NOTIFY_OK;
}

static void pmi8998_fg_unregister_notifier(void *data)
{
	struct pmi8998_fg_chip *chip = data;

	power_supply_unreg_notifier(&chip->nb);
	cancel_work_sync(&chip->full_soc_work);
	cancel_delayed_work_sync(&chip->status_changed_work);
}

static int pmi8998_fg_probe(struct platform_device *pdev)
{
	struct power_supply_config supply_config = {};
	struct power_supply_battery_info *batt_info;
	union power_supply_propval propval;
	struct pmi8998_fg_chip *chip;
	const __be32 *prop_addr;
	int irq;
	u8 dma_status;
	bool error_present;
	int ret;

	chip = devm_kzalloc(&pdev->dev, sizeof(*chip), GFP_KERNEL);
	if (!chip)
		return -ENOMEM;

	chip->dev = &pdev->dev;
	chip->ki_coeff_full_soc = -1;
	mutex_init(&chip->sram_lock);
	INIT_WORK(&chip->full_soc_work, pmi8998_fg_sync_full_soc_work);

	chip->regmap = dev_get_regmap(pdev->dev.parent, NULL);
	if (!chip->regmap) {
		dev_err(chip->dev, "Failed to locate the regmap\n");
		return -ENODEV;
	}

	/* Get base address */
	prop_addr = of_get_address(pdev->dev.of_node, 0, NULL, NULL);
	if (!prop_addr) {
		dev_err(chip->dev, "Failed to read SOC base address from dt\n");
		return -EINVAL;
	}
	chip->base = be32_to_cpu(*prop_addr);

	/*
	 * Change the FG_MEM_INT interrupt to track IACS_READY
	 * condition instead of end-of-transaction. This makes sure
	 * that the next transaction starts only after the hw is ready.
	 */
	ret = pmi8998_fg_masked_write(chip, MEM_INTF_IMA_CFG,
				      IACS_INTR_SRC_SLCT_BIT,
				      IACS_INTR_SRC_SLCT_BIT);
	if (ret) {
		dev_err(chip->dev,
			"Failed to configure interrupt sourete: %d\n", ret);
		return ret;
	}

	ret = pmi8998_fg_clear_ima(chip, true);
	if (ret && ret != -EAGAIN) {
		dev_err(chip->dev, "Failed to clear IMA exception: %d\n", ret);
		return ret;
	}

	/* Check and clear DMA errors */
	ret = pmi8998_fg_read(chip, &dma_status, MEM_IF_DMA_STS, 1);
	if (ret < 0) {
		dev_err(chip->dev, "Failed to read dma_status: %d\n", ret);
		return ret;
	}

	error_present = dma_status & (BIT(1) | BIT(2));
	ret = pmi8998_fg_masked_write(chip, MEM_IF_DMA_CTL, BIT(0),
				      error_present ? BIT(0) : 0);
	if (ret < 0) {
		dev_err(chip->dev, "Failed to write dma_ctl: %d\n", ret);
		return ret;
	}

	/* The charger named in power-supplies, if any, for status checking */
	chip->chg_psy = devm_power_supply_get_by_reference(chip->dev,
							   "power-supplies");
	if (!chip->chg_psy)
		return dev_err_probe(chip->dev, -EPROBE_DEFER,
				     "Charger supply not registered yet\n");
	if (IS_ERR(chip->chg_psy)) {
		ret = PTR_ERR(chip->chg_psy);
		dev_warn(chip->dev, "Failed to get charger supply: %d\n", ret);
		chip->chg_psy = NULL;
	}

	supply_config.drv_data = chip;

	chip->batt_psy = devm_power_supply_register(chip->dev,
						    &batt_psy_desc, &supply_config);
	if (IS_ERR(chip->batt_psy)) {
		if (PTR_ERR(chip->batt_psy) != -EPROBE_DEFER)
			dev_err(&pdev->dev, "Failed to register battery\n");
		return PTR_ERR(chip->batt_psy);
	}

	if (!power_supply_get_battery_info(chip->batt_psy, &batt_info)) {
		if (batt_info->voltage_max_design_uv > 0)
			chip->voltage_max_uv = batt_info->voltage_max_design_uv;
		power_supply_put_battery_info(chip->batt_psy, batt_info);
	}

	platform_set_drvdata(pdev, chip);

	/* Get soc-delta IRQ */
	irq = of_irq_get_byname(pdev->dev.of_node, "soc-delta");
	if (irq < 0) {
		dev_err(&pdev->dev, "Failed to get irq soc-delta byname: %d\n",
			irq);
		return irq;
	}

	ret = devm_request_threaded_irq(chip->dev, irq, NULL,
					pmi8998_fg_handle_soc_delta,
					IRQF_ONESHOT, "soc-delta", chip);
	if (ret < 0) {
		dev_err(&pdev->dev, "Failed to request soc-delta IRQ: %d\n", ret);
		return ret;
	}

	if (chip->chg_psy) {
		INIT_DELAYED_WORK(&chip->status_changed_work,
				  pmi8998_fg_status_changed_worker);

		chip->nb.notifier_call = pmi8998_fg_notifier_call;
		ret = power_supply_reg_notifier(&chip->nb);
		if (ret) {
			dev_err(chip->dev,
				"Failed to register notifier: %d\n", ret);
			return ret;
		}

		ret = devm_add_action_or_reset(chip->dev,
					       pmi8998_fg_unregister_notifier,
					       chip);
		if (ret)
			return ret;

		if (!power_supply_get_property(chip->chg_psy,
					     POWER_SUPPLY_PROP_STATUS,
					     &propval)) {
			WRITE_ONCE(chip->status, propval.intval);
			schedule_work(&chip->full_soc_work);
		}
	}

	return 0;
}

static const struct of_device_id fg_match_id_table[] = {
	{ .compatible = "qcom,pmi8998-fg" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, fg_match_id_table);

static struct platform_driver pmi8998_fg_driver = {
	.probe = pmi8998_fg_probe,
	.driver = {
		.name = "pmi8998-fg",
		.of_match_table = fg_match_id_table,
	},
};

module_platform_driver(pmi8998_fg_driver);

MODULE_AUTHOR("Caleb Connolly <caleb@connolly.tech>");
MODULE_AUTHOR("Joel Selvaraj <jo@jsfamily.in>");
MODULE_AUTHOR("Yassine Oudjana <y.oudjana@protonmail.com>");
MODULE_DESCRIPTION("Qualcomm PMIC Fuel Gauge Driver");
MODULE_LICENSE("GPL v2");
