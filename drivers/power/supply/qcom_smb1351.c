// SPDX-License-Identifier: GPL-2.0-only
/*
 * Qualcomm SMB1351 parallel (slave) charger driver for Linux 7.3.
 *
 * Self-contained regmap + power_supply implementation matching the
 * SDM660/SDM636 SMB1351 register layout and current lookup tables.
 */

#include <linux/bits.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/power_supply.h>
#include <linux/regmap.h>

#define SMB1351_CHG_CURRENT_CTRL_REG		0x00
#define SMB1351_FAST_CHG_CURRENT_MASK		GENMASK(7, 4)
#define SMB1351_FAST_CHG_CURRENT_SHIFT		4
#define SMB1351_AC_INPUT_CURRENT_LIMIT_MASK	GENMASK(3, 0)

#define SMB1351_CHG_OTH_CURRENT_CTRL_REG	0x01
#define SMB1351_PRECHG_CURRENT_MASK		GENMASK(7, 5)
#define SMB1351_PRECHG_CURRENT_SHIFT		5

#define SMB1351_VARIOUS_FUNC_REG		0x02
#define SMB1351_SUSPEND_MODE_CTRL_BIT		BIT(7)
#define SMB1351_APSD_EN_BIT			BIT(2)

#define SMB1351_VARIOUS_FUNC_2_REG		0x0e
#define SMB1351_PRECHG_TO_FASTCHG_BIT		BIT(1)

#define SMB1351_VERSION_REG			0x2e
#define SMB1351_VERSION_MASK			BIT(1)

#define SMB1351_CMD_I2C_REG			0x30
#define SMB1351_CMD_BQ_CFG_ACCESS_BIT		BIT(6)

#define SMB1351_CMD_INPUT_LIMIT_REG		0x31
#define SMB1351_CMD_SUSPEND_MODE_BIT		BIT(6)
#define SMB1351_CMD_INPUT_CURRENT_MODE_BIT	BIT(3)
#define SMB1351_CMD_USB_2_3_SEL_BIT		BIT(2)
#define SMB1351_CMD_USB_1_5_AC_CTRL_MASK	GENMASK(1, 0)
#define SMB1351_CMD_USB_100_MODE		0x00
#define SMB1351_CMD_USB_AC_MODE			0x01
#define SMB1351_CMD_USB_500_MODE		0x02

#define SMB1351_CMD_CHG_REG			0x32
#define SMB1351_CMD_CHG_EN_BIT			BIT(1)

#define SMB1351_STATUS_0_REG			0x36

static const int smb1351_usb_current_ma[] = {
	500, 685, 1000, 1100, 1200, 1300, 1500, 1600,
	1700, 1800, 2000, 2200, 2500, 3000,
};

static const int smb1351_fast_current_ma[] = {
	1000, 1200, 1400, 1600, 1800, 2000, 2200, 2400,
	2600, 2800, 3000, 3400, 3600, 3800, 4000, 4640,
};

static const int smb1351_pre_current_ma[] = {
	200, 300, 400, 500, 600, 700,
};

struct smb1351_dev {
	struct device *dev;
	struct regmap *regmap;
	struct power_supply *psy;
	bool is_smb1350;
	bool enabled;
	int fcc_ua;
	int icl_ua;
};

static const struct regmap_config smb1351_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = 0x4f,
};

static int smb1351_enable_volatile_writes(struct smb1351_dev *chip)
{
	return regmap_update_bits(chip->regmap, SMB1351_CMD_I2C_REG,
				  SMB1351_CMD_BQ_CFG_ACCESS_BIT,
				  SMB1351_CMD_BQ_CFG_ACCESS_BIT);
}

static int smb1351_set_enabled(struct smb1351_dev *chip, bool enable)
{
	int ret;

	ret = smb1351_enable_volatile_writes(chip);
	if (ret)
		return ret;

	ret = regmap_update_bits(chip->regmap, SMB1351_VARIOUS_FUNC_REG,
				 SMB1351_APSD_EN_BIT | SMB1351_SUSPEND_MODE_CTRL_BIT,
				 0);
	if (ret)
		return ret;

	ret = regmap_update_bits(chip->regmap, SMB1351_CMD_INPUT_LIMIT_REG,
				 SMB1351_CMD_SUSPEND_MODE_BIT,
				 enable ? 0 : SMB1351_CMD_SUSPEND_MODE_BIT);
	if (ret)
		return ret;

	ret = regmap_update_bits(chip->regmap, SMB1351_CMD_CHG_REG,
				 SMB1351_CMD_CHG_EN_BIT,
				 enable ? SMB1351_CMD_CHG_EN_BIT : 0);
	if (!ret)
		chip->enabled = enable;

	return ret;
}

static int smb1351_set_fcc(struct smb1351_dev *chip, int ua)
{
	int ma = max(ua / 1000, 0);
	int i, ret;

	ret = smb1351_enable_volatile_writes(chip);
	if (ret)
		return ret;

	if (ma < smb1351_fast_current_ma[0]) {
		for (i = ARRAY_SIZE(smb1351_pre_current_ma) - 1; i >= 0; i--) {
			if (smb1351_pre_current_ma[i] <= ma)
				break;
		}
		if (i < 0)
			i = 0;

		ret = regmap_update_bits(chip->regmap, SMB1351_CHG_OTH_CURRENT_CTRL_REG,
					 SMB1351_PRECHG_CURRENT_MASK,
					 i << SMB1351_PRECHG_CURRENT_SHIFT);
		if (ret)
			return ret;

		ret = regmap_update_bits(chip->regmap, SMB1351_VARIOUS_FUNC_2_REG,
					 SMB1351_PRECHG_TO_FASTCHG_BIT,
					 SMB1351_PRECHG_TO_FASTCHG_BIT);
		if (!ret)
			chip->fcc_ua = smb1351_pre_current_ma[i] * 1000;
		return ret;
	}

	if (chip->is_smb1350 && ma > 2600)
		ma = 2600;

	for (i = ARRAY_SIZE(smb1351_fast_current_ma) - 1; i >= 0; i--) {
		if (smb1351_fast_current_ma[i] <= ma)
			break;
	}
	if (i < 0)
		i = 0;

	ret = regmap_update_bits(chip->regmap, SMB1351_VARIOUS_FUNC_2_REG,
				 SMB1351_PRECHG_TO_FASTCHG_BIT, 0);
	if (ret)
		return ret;

	ret = regmap_update_bits(chip->regmap, SMB1351_CHG_CURRENT_CTRL_REG,
				 SMB1351_FAST_CHG_CURRENT_MASK,
				 i << SMB1351_FAST_CHG_CURRENT_SHIFT);
	if (!ret)
		chip->fcc_ua = smb1351_fast_current_ma[i] * 1000;

	return ret;
}

static int smb1351_set_icl(struct smb1351_dev *chip, int ua)
{
	int ma = max(ua / 1000, 0);
	unsigned int cmd_val = SMB1351_CMD_INPUT_CURRENT_MODE_BIT;
	int i, ret;

	ret = smb1351_enable_volatile_writes(chip);
	if (ret)
		return ret;

	if (ma <= 2) {
		ret = regmap_update_bits(chip->regmap, SMB1351_CMD_INPUT_LIMIT_REG,
					 SMB1351_CMD_SUSPEND_MODE_BIT,
					 SMB1351_CMD_SUSPEND_MODE_BIT);
		if (!ret)
			chip->icl_ua = 0;
		return ret;
	}

	if (ma < 500) {
		cmd_val |= SMB1351_CMD_USB_100_MODE;
		ma = 100;
	} else if (ma == 500) {
		cmd_val |= SMB1351_CMD_USB_500_MODE;
	} else {
		cmd_val |= SMB1351_CMD_USB_AC_MODE;
		for (i = ARRAY_SIZE(smb1351_usb_current_ma) - 1; i >= 0; i--) {
			if (smb1351_usb_current_ma[i] <= ma)
				break;
		}
		if (i < 0)
			i = 0;
		ret = regmap_update_bits(chip->regmap, SMB1351_CHG_CURRENT_CTRL_REG,
					 SMB1351_AC_INPUT_CURRENT_LIMIT_MASK, i);
		if (ret)
			return ret;
		ma = smb1351_usb_current_ma[i];
	}

	ret = regmap_update_bits(chip->regmap, SMB1351_CMD_INPUT_LIMIT_REG,
				 SMB1351_CMD_INPUT_CURRENT_MODE_BIT |
				 SMB1351_CMD_USB_2_3_SEL_BIT |
				 SMB1351_CMD_USB_1_5_AC_CTRL_MASK,
				 cmd_val);
	if (!ret)
		chip->icl_ua = ma * 1000;

	return ret;
}

static enum power_supply_property smb1351_props[] = {
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX,
	POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT,
};

static int smb1351_get_prop(struct power_supply *psy,
			    enum power_supply_property psp,
			    union power_supply_propval *val)
{
	struct smb1351_dev *chip = power_supply_get_drvdata(psy);
	unsigned int regval = 0;
	int ret;

	switch (psp) {
	case POWER_SUPPLY_PROP_STATUS:
		ret = regmap_read(chip->regmap, SMB1351_STATUS_0_REG, &regval);
		if (ret)
			return ret;
		val->intval = chip->enabled ? POWER_SUPPLY_STATUS_CHARGING :
					      POWER_SUPPLY_STATUS_NOT_CHARGING;
		return 0;
	case POWER_SUPPLY_PROP_ONLINE:
		val->intval = chip->enabled;
		return 0;
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX:
		val->intval = chip->fcc_ua;
		return 0;
	case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:
		val->intval = chip->icl_ua;
		return 0;
	default:
		return -EINVAL;
	}
}

static int smb1351_set_prop(struct power_supply *psy,
			    enum power_supply_property psp,
			    const union power_supply_propval *val)
{
	struct smb1351_dev *chip = power_supply_get_drvdata(psy);

	switch (psp) {
	case POWER_SUPPLY_PROP_ONLINE:
		return smb1351_set_enabled(chip, !!val->intval);
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX:
		return smb1351_set_fcc(chip, val->intval);
	case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:
		return smb1351_set_icl(chip, val->intval);
	default:
		return -EINVAL;
	}
}

static int smb1351_prop_is_writeable(struct power_supply *psy,
				     enum power_supply_property psp)
{
	return psp == POWER_SUPPLY_PROP_ONLINE ||
	       psp == POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX ||
	       psp == POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT;
}

static const struct power_supply_desc smb1351_psy_desc = {
	.name = "parallel",
	.type = POWER_SUPPLY_TYPE_USB,
	.properties = smb1351_props,
	.num_properties = ARRAY_SIZE(smb1351_props),
	.get_property = smb1351_get_prop,
	.set_property = smb1351_set_prop,
	.property_is_writeable = smb1351_prop_is_writeable,
};

static int smb1351_probe(struct i2c_client *client)
{
	struct power_supply_config cfg = {};
	struct smb1351_dev *chip;
	unsigned int ver = 0;
	int ret;

	chip = devm_kzalloc(&client->dev, sizeof(*chip), GFP_KERNEL);
	if (!chip)
		return -ENOMEM;

	chip->dev = &client->dev;
	chip->regmap = devm_regmap_init_i2c(client, &smb1351_regmap_config);
	if (IS_ERR(chip->regmap))
		return PTR_ERR(chip->regmap);

	ret = regmap_read(chip->regmap, SMB1351_VERSION_REG, &ver);
	if (ret)
		return -ENODEV;

	chip->is_smb1350 = !!(ver & SMB1351_VERSION_MASK);

	/* Keep slave charger suspended until userspace/main charger enables it. */
	ret = smb1351_set_enabled(chip, false);
	if (ret)
		return dev_err_probe(&client->dev, ret,
				     "Failed to disable SMB1351 on probe\n");

	cfg.drv_data = chip;
	cfg.fwnode = dev_fwnode(&client->dev);
	chip->psy = devm_power_supply_register(&client->dev, &smb1351_psy_desc, &cfg);
	if (IS_ERR(chip->psy))
		return PTR_ERR(chip->psy);

	i2c_set_clientdata(client, chip);
	return 0;
}

static const struct of_device_id smb1351_of_match[] = {
	{ .compatible = "qcom,smb1351-charger" },
	{ }
};
MODULE_DEVICE_TABLE(of, smb1351_of_match);

static struct i2c_driver smb1351_driver = {
	.driver = {
		.name = "qcom-smb1351",
		.of_match_table = smb1351_of_match,
	},
	.probe = smb1351_probe,
};
module_i2c_driver(smb1351_driver);

MODULE_DESCRIPTION("Qualcomm SMB1351 parallel charger driver");
MODULE_LICENSE("GPL");
