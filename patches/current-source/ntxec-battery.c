// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Minimal battery driver for the Netronix embedded controller used by
 * the original Tolino Shine (EC firmware 0xc851).
 *
 * The raw battery sample is read from EC register 0x41. The conversion
 * table and interpolation behavior were recovered from the vendor
 * Linux 2.6.35 kernel.
 *
 * Charger state is intentionally not exposed yet because the status
 * register semantics have not been fully verified.
 */

#include <linux/errno.h>
#include <linux/mfd/ntxec.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/regmap.h>
#include <linux/types.h>

#define NTXEC_REG_BATTERY_RAW		0x41

#define NTXEC_BATTERY_EMPTY_UV		3400000
#define NTXEC_BATTERY_FULL_UV		4100000

struct ntxec_battery {
	struct ntxec *ec;
	struct power_supply *psy;
};

/*
 * Raw ADC thresholds corresponding to 3.0 V through 4.2 V in 0.1 V
 * increments.
 */
static const u16 ntxec_battery_raw_table[] = {
	767, 791, 812, 833, 852, 877, 903,
	928, 950, 979, 993, 1019, 1023,
};

static int ntxec_battery_raw_to_uv(unsigned int raw)
{
	unsigned int i;
	unsigned int low;
	unsigned int high;
	unsigned int delta;
	unsigned int offset;

	raw &= 0x7fff;

	if (raw <= ntxec_battery_raw_table[0])
		return 3000000;

	for (i = 1; i < ARRAY_SIZE(ntxec_battery_raw_table); i++) {
		if (raw <= ntxec_battery_raw_table[i]) {
			low = ntxec_battery_raw_table[i - 1];
			high = ntxec_battery_raw_table[i];

			if (high == low)
				return 3000000 + i * 100000;

			delta = raw - low;
			offset = DIV_ROUND_CLOSEST(delta * 100000,
						   high - low);

			return 3000000 + (i - 1) * 100000 + offset;
		}
	}

	return 4200000;
}

static int ntxec_battery_read_voltage(struct ntxec_battery *bat,
				      int *voltage_uv)
{
	unsigned int raw;
	int ret;

	ret = regmap_read(bat->ec->regmap, NTXEC_REG_BATTERY_RAW, &raw);
	if (ret)
		return ret;

	if (!(raw & 0x7fff))
		return -ENODATA;

	*voltage_uv = ntxec_battery_raw_to_uv(raw);

	return 0;
}

static int ntxec_battery_voltage_to_capacity(int voltage_uv)
{
	if (voltage_uv <= NTXEC_BATTERY_EMPTY_UV)
		return 0;

	if (voltage_uv >= NTXEC_BATTERY_FULL_UV)
		return 100;

	return DIV_ROUND_CLOSEST(
		(voltage_uv - NTXEC_BATTERY_EMPTY_UV) * 100,
		NTXEC_BATTERY_FULL_UV - NTXEC_BATTERY_EMPTY_UV);
}

static enum power_supply_property ntxec_battery_properties[] = {
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_CAPACITY,
};

static int ntxec_battery_get_property(struct power_supply *psy,
				      enum power_supply_property psp,
				      union power_supply_propval *val)
{
	struct ntxec_battery *bat = power_supply_get_drvdata(psy);
	int voltage_uv;
	int ret;

	switch (psp) {
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = 1;
		return 0;

	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		ret = ntxec_battery_read_voltage(bat, &voltage_uv);
		if (ret)
			return ret;

		val->intval = voltage_uv;
		return 0;

	case POWER_SUPPLY_PROP_CAPACITY:
		ret = ntxec_battery_read_voltage(bat, &voltage_uv);
		if (ret)
			return ret;

		val->intval =
			ntxec_battery_voltage_to_capacity(voltage_uv);
		return 0;

	default:
		return -EINVAL;
	}
}

static const struct power_supply_desc ntxec_battery_desc = {
	.name = "ntxec-battery",
	.type = POWER_SUPPLY_TYPE_BATTERY,
	.properties = ntxec_battery_properties,
	.num_properties = ARRAY_SIZE(ntxec_battery_properties),
	.get_property = ntxec_battery_get_property,
};

static int ntxec_battery_probe(struct platform_device *pdev)
{
	struct power_supply_config psy_cfg = {};
	struct ntxec_battery *bat;

	bat = devm_kzalloc(&pdev->dev, sizeof(*bat), GFP_KERNEL);
	if (!bat)
		return -ENOMEM;

	bat->ec = dev_get_drvdata(pdev->dev.parent);
	if (!bat->ec)
		return -ENODEV;

	platform_set_drvdata(pdev, bat);

	psy_cfg.drv_data = bat;
	psy_cfg.of_node = pdev->dev.parent->of_node;

	bat->psy = devm_power_supply_register(&pdev->dev,
					      &ntxec_battery_desc,
					      &psy_cfg);
	if (IS_ERR(bat->psy))
		return dev_err_probe(&pdev->dev, PTR_ERR(bat->psy),
				     "failed to register battery\n");

	dev_info(&pdev->dev, "registered minimal c851 battery support\n");

	return 0;
}

static struct platform_driver ntxec_battery_driver = {
	.probe = ntxec_battery_probe,
	.driver = {
		.name = "ntxec-battery",
	},
};
module_platform_driver(ntxec_battery_driver);

MODULE_AUTHOR("VBound and contributors");
MODULE_DESCRIPTION("Minimal battery driver for Tolino Shine NTXEC c851");
MODULE_LICENSE("GPL");
MODULE_ALIAS("platform:ntxec-battery");
