// SPDX-License-Identifier: GPL-2.0-only
/*
 * Qualcomm SMB1355 parallel (slave) charger driver for Linux 7.3.
 *
 * Self-contained regmap + power_supply implementation for Xiaomi Mi 8 Lite
 * (platina) without legacy downstream pmic-voter dependencies.
 */

#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/power_supply.h>
#include <linux/regmap.h>

#define SMB1355_CHG_STATUS_1		0x1006
#define SMB1355_CHG_ENABLE_CMD		0x1042
#define SMB1355_FAST_CHG_CURRENT_CFG	0x1061
#define SMB1355_FLOAT_VOLTAGE_CFG	0x1070
#define SMB1355_USBIN_CURRENT_LIMIT_CFG	0x1370

#define SMB1355_CHARGING_ENABLE_BIT	BIT(0)
#define SMB1355_CHG_STAT_MASK		GENMASK(2, 0)

#define SMB1355_FCC_MIN_UA		0
#define SMB1355_FCC_MAX_UA		3000000
#define SMB1355_FCC_STEP_UA		25000

#define SMB1355_ICL_MIN_UA		100000
#define SMB1355_ICL_MAX_UA		3000000
#define SMB1355_ICL_STEP_UA		30000

struct smb1355_dev {
	struct device *dev;
	struct regmap *regmap;
	struct power_supply *psy;
	bool enabled;
	int fcc_ua;
	int icl_ua;
};

static const struct regmap_config smb1355_regmap_config = {
	.reg_bits = 16,
	.val_bits = 8,
	.max_register = 0x16ff,
};

static int smb1355_set_enabled(struct smb1355_dev *chip, bool enable)
{
	int ret;

	ret = regmap_update_bits(chip->regmap, SMB1355_CHG_ENABLE_CMD,
				 SMB1355_CHARGING_ENABLE_BIT,
				 enable ? SMB1355_CHARGING_ENABLE_BIT : 0);
	if (!ret)
		chip->enabled = enable;
	return ret;
}

static int smb1355_set_current_range(struct smb1355_dev *chip, unsigned int reg,
				     int ua, int min_ua, int max_ua, int step_ua,
				     int *cached)
{
	int clamped = clamp(ua, min_ua, max_ua);
	unsigned int val = (clamped - min_ua) / step_ua;
	int ret;

	ret = regmap_write(chip->regmap, reg, val);
	if (!ret)
		*cached = min_ua + val * step_ua;
	return ret;
}

static enum power_supply_property smb1355_props[] = {
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX,
	POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT,
};

static int smb1355_get_prop(struct power_supply *psy,
			    enum power_supply_property psp,
			    union power_supply_propval *val)
{
	struct smb1355_dev *chip = power_supply_get_drvdata(psy);
	unsigned int regval = 0;
	int ret;

	switch (psp) {
	case POWER_SUPPLY_PROP_STATUS:
		ret = regmap_read(chip->regmap, SMB1355_CHG_STATUS_1, &regval);
		if (ret)
			return ret;
		if (!chip->enabled || !(regval & SMB1355_CHG_STAT_MASK))
			val->intval = POWER_SUPPLY_STATUS_NOT_CHARGING;
		else
			val->intval = POWER_SUPPLY_STATUS_CHARGING;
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

static int smb1355_set_prop(struct power_supply *psy,
			    enum power_supply_property psp,
			    const union power_supply_propval *val)
{
	struct smb1355_dev *chip = power_supply_get_drvdata(psy);

	switch (psp) {
	case POWER_SUPPLY_PROP_ONLINE:
		return smb1355_set_enabled(chip, !!val->intval);
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX:
		return smb1355_set_current_range(chip, SMB1355_FAST_CHG_CURRENT_CFG,
						 val->intval, SMB1355_FCC_MIN_UA,
						 SMB1355_FCC_MAX_UA, SMB1355_FCC_STEP_UA,
						 &chip->fcc_ua);
	case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:
		return smb1355_set_current_range(chip, SMB1355_USBIN_CURRENT_LIMIT_CFG,
						 val->intval, SMB1355_ICL_MIN_UA,
						 SMB1355_ICL_MAX_UA, SMB1355_ICL_STEP_UA,
						 &chip->icl_ua);
	default:
		return -EINVAL;
	}
}

static int smb1355_prop_is_writeable(struct power_supply *psy,
				     enum power_supply_property psp)
{
	return psp == POWER_SUPPLY_PROP_ONLINE ||
	       psp == POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX ||
	       psp == POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT;
}

static const struct power_supply_desc smb1355_psy_desc = {
	.name = "parallel",
	.type = POWER_SUPPLY_TYPE_USB,
	.properties = smb1355_props,
	.num_properties = ARRAY_SIZE(smb1355_props),
	.get_property = smb1355_get_prop,
	.set_property = smb1355_set_prop,
	.property_is_writeable = smb1355_prop_is_writeable,
};

static int smb1355_probe(struct i2c_client *client)
{
	struct power_supply_config cfg = {};
	struct smb1355_dev *chip;
	unsigned int val = 0;
	int ret;

	chip = devm_kzalloc(&client->dev, sizeof(*chip), GFP_KERNEL);
	if (!chip)
		return -ENOMEM;

	chip->dev = &client->dev;
	chip->regmap = devm_regmap_init_i2c(client, &smb1355_regmap_config);
	if (IS_ERR(chip->regmap))
		return PTR_ERR(chip->regmap);

	ret = regmap_read(chip->regmap, SMB1355_CHG_STATUS_1, &val);
	if (ret)
		return -ENODEV;

	/* Keep slave charger disabled until userspace/main charger enables it. */
	ret = smb1355_set_enabled(chip, false);
	if (ret)
		return dev_err_probe(&client->dev, ret,
				     "Failed to disable SMB1355 on probe\n");

	cfg.drv_data = chip;
	cfg.fwnode = dev_fwnode(&client->dev);
	chip->psy = devm_power_supply_register(&client->dev, &smb1355_psy_desc, &cfg);
	if (IS_ERR(chip->psy))
		return PTR_ERR(chip->psy);

	i2c_set_clientdata(client, chip);
	return 0;
}

static const struct of_device_id smb1355_of_match[] = {
	{ .compatible = "qcom,smb1355" },
	{ }
};
MODULE_DEVICE_TABLE(of, smb1355_of_match);

static struct i2c_driver smb1355_driver = {
	.driver = {
		.name = "qcom-smb1355",
		.of_match_table = smb1355_of_match,
	},
	.probe = smb1355_probe,
};
module_i2c_driver(smb1355_driver);

MODULE_DESCRIPTION("Qualcomm SMB1355 parallel charger driver");
MODULE_LICENSE("GPL");
